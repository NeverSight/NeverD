//! Synthetic-input execution explorer for frozen Solana SBF programs.
//!
//! Loads one program into LiteSVM (mainnet feature set, register tracing on),
//! executes generated top-level instructions from the program entry, and keeps
//! every LiteSVM-format register trace that reaches a CALLX site/target pair
//! not seen before.  Inputs are complete transactions: instruction data plus
//! account states.  Nothing is injected into a running VM.

use std::{
    collections::{HashMap, HashSet},
    fs,
    io::Write,
    path::{Path, PathBuf},
    str::FromStr,
    sync::{Arc, Mutex},
    time::Instant,
};

use litesvm::{InvocationInspectCallback, LiteSVM};
use sha2::{Digest, Sha256};
use solana_account::Account;
use solana_address::Address;
use solana_compute_budget::compute_budget::ComputeBudget;
use solana_instruction::{AccountMeta, Instruction};
use solana_message::Message;
use solana_program_runtime::invoke_context::{Executable, InvokeContext, RegisterTrace};
use solana_transaction::{sanitized::SanitizedTransaction, Transaction};
use solana_transaction_context::{instruction::InstructionContext, IndexOfAccount};

/// Operands of unequal `sol_memcmp_` calls seen during the last transaction.
/// Search-only: evidence traces come from an unmodified runtime replay.
static MEMCMP: Mutex<Vec<(Vec<u8>, Vec<u8>)>> = Mutex::new(Vec::new());

solana_program_runtime::solana_sbpf::declare_builtin_function!(
    /// `sol_memcmp_` that records unequal operands, then runs the official syscall.
    SyscallMemcmpObserved,
    fn rust(
        invoke_context: &mut InvokeContext<'static, 'static>,
        s1_addr: u64,
        s2_addr: u64,
        n: u64,
        cmp_result_addr: u64,
        arg5: u64,
    ) -> Result<u64, Box<dyn std::error::Error>> {
        if (4..=64).contains(&n) {
            let check_aligned = invoke_context.get_check_aligned();
            if let Ok(mapping) = invoke_context.memory_contexts.memory_mapping_mut() {
                use solana_program_runtime::memory::translate_slice;
                if let (Ok(a), Ok(b)) = (
                    translate_slice::<u8>(mapping, s1_addr, n, check_aligned),
                    translate_slice::<u8>(mapping, s2_addr, n, check_aligned),
                ) {
                    if a != b {
                        let mut log = MEMCMP.lock().unwrap();
                        if log.len() < 256 {
                            log.push((a.to_vec(), b.to_vec()));
                        }
                    }
                }
            }
        }
        <solana_syscalls::SyscallMemcmp as solana_program_runtime::solana_sbpf::program::BuiltinFunctionDefinition<_>>::rust(
            invoke_context, s1_addr, s2_addr, n, cmp_result_addr, arg5,
        )
    }
);

const EDGE_BITS: usize = 22;
const EDGE_MASK: u64 = (1 << EDGE_BITS) - 1;
const MAX_CMP: usize = 65536;
const MAX_DATA: usize = 1024;
const MAX_ACCOUNTS: usize = 40;
const MAX_ACCOUNT_DATA: usize = 64 * 1024;

// ---------------------------------------------------------------- utilities

struct Rng(u64);
impl Rng {
    fn next(&mut self) -> u64 {
        let mut x = self.0;
        x ^= x >> 12;
        x ^= x << 25;
        x ^= x >> 27;
        self.0 = x;
        x.wrapping_mul(0x2545F4914F6CDD1D)
    }
    fn below(&mut self, n: usize) -> usize {
        if n == 0 {
            0
        } else {
            (self.next() % n as u64) as usize
        }
    }
    fn chance(&mut self, num: u64, den: u64) -> bool {
        self.next() % den < num
    }
    fn key(&mut self) -> [u8; 32] {
        let mut k = [0u8; 32];
        for c in k.chunks_mut(8) {
            c.copy_from_slice(&self.next().to_le_bytes());
        }
        k
    }
    /// Public key of a real ed25519 keypair, so the account could sign.
    fn signer_key(&mut self) -> [u8; 32] {
        use solana_signer::Signer;
        solana_keypair::Keypair::new_from_array(self.key()).pubkey().to_bytes()
    }
}

fn sha256_hex(bytes: &[u8]) -> String {
    hex::encode(Sha256::digest(bytes))
}

fn addr(s: &str) -> Address {
    Address::from_str(s).unwrap_or_else(|_| panic!("bad address {s}"))
}

fn as_bytes<T>(slice: &[T]) -> &[u8] {
    unsafe { std::slice::from_raw_parts(slice.as_ptr() as *const u8, std::mem::size_of_val(slice)) }
}

// ------------------------------------------------------------- ELF parsing

struct Section {
    name: String,
    addr: u64,
    off: usize,
    size: usize,
}

fn sections(elf: &[u8]) -> Vec<Section> {
    let rd16 = |o: usize| u16::from_le_bytes(elf[o..o + 2].try_into().unwrap()) as usize;
    let rd32 = |o: usize| u32::from_le_bytes(elf[o..o + 4].try_into().unwrap()) as usize;
    let rd64 = |o: usize| u64::from_le_bytes(elf[o..o + 8].try_into().unwrap());
    let shoff = rd64(0x28) as usize;
    let shentsize = rd16(0x3a);
    let shnum = rd16(0x3c);
    let shstrndx = rd16(0x3e);
    let hdr = |i: usize| shoff + i * shentsize;
    let stroff = rd64(hdr(shstrndx) + 24) as usize;
    let mut out = Vec::new();
    for i in 0..shnum {
        let h = hdr(i);
        let name_off = stroff + rd32(h);
        let end = elf[name_off..].iter().position(|&b| b == 0).unwrap_or(0);
        out.push(Section {
            name: String::from_utf8_lossy(&elf[name_off..name_off + end]).into_owned(),
            addr: rd64(h + 16),
            off: rd64(h + 24) as usize,
            size: rd64(h + 32) as usize,
        });
    }
    out
}

fn is_cond_jump(op: u8) -> bool {
    let class = op & 7;
    if class != 5 && class != 6 {
        return false;
    }
    matches!(op & 0xf0, 0x10 | 0x20 | 0x30 | 0x40 | 0x50 | 0x60 | 0x70 | 0xa0 | 0xb0 | 0xc0 | 0xd0)
}

/// Constants a program compares against or materializes.
fn dictionary(elf: &[u8]) -> (Vec<u64>, Vec<[u8; 32]>) {
    let secs = sections(elf);
    let mut words = HashSet::new();
    let mut keys = Vec::new();
    for s in &secs {
        if s.off + s.size > elf.len() {
            continue;
        }
        let b = &elf[s.off..s.off + s.size];
        if s.name == ".text" {
            let n = b.len() / 8;
            for i in 0..n {
                let ins = &b[i * 8..i * 8 + 8];
                let op = ins[0];
                let imm = i32::from_le_bytes(ins[4..8].try_into().unwrap());
                if op == 0x18 && i + 1 < n {
                    let hi = u32::from_le_bytes(b[(i + 1) * 8 + 4..(i + 1) * 8 + 8].try_into().unwrap());
                    words.insert((imm as u32 as u64) | ((hi as u64) << 32));
                } else if (is_cond_jump(op) && op & 8 == 0) || op == 0xb7 || op == 0xb4 {
                    words.insert(imm as i64 as u64);
                }
            }
        } else if s.name.starts_with(".rodata") || s.name.starts_with(".data.rel.ro") {
            // 32-byte windows that look like public keys (high byte diversity).
            let mut o = 0;
            while o + 32 <= b.len() {
                let w = &b[o..o + 32];
                let distinct = w.iter().collect::<HashSet<_>>().len();
                if distinct >= 24 {
                    keys.push(w.try_into().unwrap());
                }
                o += 8;
            }
        }
    }
    let mut words: Vec<u64> = words.into_iter().collect();
    words.sort_unstable();
    keys.sort_unstable();
    keys.dedup();
    if keys.len() > 4096 {
        keys.truncate(4096);
    }
    (words, keys)
}

// ------------------------------------------------------------------ inputs

#[derive(Clone)]
struct Acct {
    key: [u8; 32],
    known: bool,
    owner: [u8; 32],
    lamports: u64,
    data: Vec<u8>,
    executable: bool,
    signer: bool,
    writable: bool,
}

#[derive(Clone)]
struct Input {
    data: Vec<u8>,
    accts: Vec<Acct>,
}

struct Entry {
    input: Input,
    cmps: Vec<(u64, u64)>,
    keys: Vec<([u8; 32], [u8; 32])>,
    picks: u32,
    depth: usize,
    near: usize,
    outcome: String,
}

// --------------------------------------------------------------- the tracer

#[derive(Default)]
struct Shared {
    target: Option<Address>,
    edges: Vec<u8>,
    pcs: Vec<bool>,
    pairs: HashSet<(u64, u64)>,
    record: bool,
    // Results of the last transaction.
    new_edges: usize,
    new_pairs: Vec<(u64, u64, usize)>,
    cmps: Vec<(u64, u64)>,
    traces: Vec<(Vec<[u64; 12]>, Vec<u8>)>,
    steps: usize,
    invocations: usize,
    dump: Option<PathBuf>,
    stamp: Vec<u32>,
    epoch: u32,
    depth: usize,
    /// Slots near still-open CALLX sites; distinct ones executed this transaction.
    keep: Vec<u8>,
    near: usize,
}

fn dump_static(exe: &Executable, dir: &Path) {
    use solana_program_runtime::solana_sbpf::{ebpf, static_analysis::Analysis};
    let analysis = Analysis::from_executable(exe).expect("static analysis");
    fs::create_dir_all(dir).unwrap();
    let mut asm = Vec::new();
    analysis.disassemble(&mut asm).unwrap();
    fs::write(dir.join("program.asm"), asm).unwrap();
    let by_name: HashMap<&str, usize> = analysis.functions.iter().map(|(pc, (_, n))| (n.as_str(), *pc)).collect();
    let mut calls = Vec::new();
    let mut callx = Vec::new();
    for insn in &analysis.instructions {
        if insn.opc == ebpf::CALL_IMM {
            let text = analysis.disassemble_instruction(insn, insn.ptr);
            let name = text.trim_start_matches("call ").trim();
            if let Some(t) = by_name.get(name) {
                calls.push(serde_json::json!([insn.ptr, t]));
            } else {
                calls.push(serde_json::json!([insn.ptr, name]));
            }
        } else if insn.opc == ebpf::CALL_REG {
            callx.push(insn.ptr);
        }
    }
    let functions: Vec<serde_json::Value> = analysis.functions.iter().map(|(pc, (_, n))| serde_json::json!([pc, n])).collect();
    let v = serde_json::json!({"entrypoint": analysis.entrypoint, "functions": functions, "calls": calls, "callx": callx});
    fs::write(dir.join("static.json"), serde_json::to_vec(&v).unwrap()).unwrap();
}

struct Tracer(Arc<Mutex<Shared>>);

impl InvocationInspectCallback for Tracer {
    fn before_invocation(
        &self,
        _: &LiteSVM,
        _: &SanitizedTransaction,
        _: &[IndexOfAccount],
        _: &mut InvokeContext,
        _: bool,
    ) {
    }

    fn after_invocation(
        &self,
        _: &LiteSVM,
        _: &SanitizedTransaction,
        _: &[IndexOfAccount],
        invoke_context: &InvokeContext,
        enabled: bool,
    ) {
        if !enabled {
            return;
        }
        invoke_context.iterate_vm_traces(
            &|ctx: InstructionContext, exe: &Executable, trace: RegisterTrace| {
                let Ok(pid) = ctx.get_program_key() else { return };
                let mut s = self.0.lock().unwrap();
                if trace.is_empty() {
                    return;
                }
                if Some(*pid) != s.target {
                    let (_, text) = exe.get_text_bytes();
                    let slots = text.len() / 8;
                    let mut cmps: HashSet<(u64, u64)> = s.cmps.iter().copied().collect();
                    for row in trace.iter() {
                        let p = row[11] as usize;
                        if p >= slots || cmps.len() >= MAX_CMP {
                            break;
                        }
                        let ins = &text[p * 8..p * 8 + 8];
                        let op = ins[0];
                        if is_cond_jump(op) {
                            let dst = row[(ins[1] & 0xf) as usize];
                            let src = if op & 8 != 0 {
                                row[(ins[1] >> 4) as usize]
                            } else {
                                i32::from_le_bytes(ins[4..8].try_into().unwrap()) as i64 as u64
                            };
                            let (a, b) = if op & 7 == 6 { (dst & 0xffff_ffff, src & 0xffff_ffff) } else { (dst, src) };
                            if a != b {
                                cmps.insert((a, b));
                            }
                        }
                    }
                    s.cmps = cmps.into_iter().collect();
                    return;
                }
                if let Some(dir) = s.dump.take() {
                    dump_static(exe, &dir);
                }
                let (_, text) = exe.get_text_bytes();
                let slots = text.len() / 8;
                if s.pcs.len() < slots {
                    s.pcs.resize(slots, false);
                }
                s.invocations += 1;
                s.steps += trace.len();
                if s.stamp.len() < slots {
                    s.stamp.resize(slots, 0);
                }
                let mut prev = 0u64;
                let mut fresh = Vec::new();
                let mut cmps: HashSet<(u64, u64)> = s.cmps.iter().copied().collect();
                for (i, row) in trace.iter().enumerate() {
                    let pc = row[11];
                    let h = ((prev.wrapping_mul(0x9E3779B97F4A7C15)) ^ pc) & EDGE_MASK;
                    let (byte, bit) = ((h >> 3) as usize, 1u8 << (h & 7));
                    if s.edges[byte] & bit == 0 {
                        s.edges[byte] |= bit;
                        s.new_edges += 1;
                    }
                    prev = pc;
                    let p = pc as usize;
                    if p >= slots {
                        continue;
                    }
                    s.pcs[p] = true;
                    let epoch = s.epoch;
                    if s.stamp[p] != epoch {
                        s.stamp[p] = epoch;
                        s.depth += 1;
                        if s.keep.get(p).copied().unwrap_or(0) != 0 {
                            s.near += 1;
                        }
                    }
                    let ins = &text[p * 8..p * 8 + 8];
                    let op = ins[0];
                    if op == 0x8d {
                        if let Some(next) = trace.get(i + 1) {
                            if s.pairs.insert((pc, next[11])) {
                                fresh.push((pc, next[11], i));
                            }
                        }
                    } else if is_cond_jump(op) && cmps.len() < MAX_CMP {
                        let dst = row[(ins[1] & 0xf) as usize];
                        let src = if op & 8 != 0 {
                            row[(ins[1] >> 4) as usize]
                        } else {
                            i32::from_le_bytes(ins[4..8].try_into().unwrap()) as i64 as u64
                        };
                        let (a, b) = if op & 7 == 6 { (dst & 0xffff_ffff, src & 0xffff_ffff) } else { (dst, src) };
                        if a != b {
                            cmps.insert((a, b));
                        }
                    }
                }
                s.cmps = cmps.into_iter().collect();
                if !fresh.is_empty() || s.record {
                    let mut insns = Vec::with_capacity(trace.len() * 8);
                    for row in trace {
                        let p = row[11] as usize;
                        insns.extend_from_slice(&text[p * 8..p * 8 + 8]);
                    }
                    s.traces.push((trace.to_vec(), insns));
                }
                s.new_pairs.extend(fresh);
            },
        );
    }
}

// ---------------------------------------------------------------- explorer

struct Explorer {
    svm: LiteSVM,
    shared: Arc<Mutex<Shared>>,
    program: Address,
    program_key: [u8; 32],
    payer: Address,
    known: Vec<[u8; 32]>,
    words: Vec<u64>,
    keys: Vec<[u8; 32]>,
    elf_sha: String,
    out: PathBuf,
    rng: Rng,
    execs: u64,
    corpus: Vec<Entry>,
    cu_limit: u64,
    protected: HashSet<[u8; 32]>,
    last_outcome: String,
    last_keys: Vec<([u8; 32], [u8; 32])>,
    last_extra_cmps: Vec<(u64, u64)>,
    last_depth: usize,
    last_near: usize,
    last_logs: Vec<String>,
    last_lr: Vec<([u8; 32], [u8; 32])>,
    last_memcmp8: Vec<(u64, u64)>,
    last_cmps: Vec<(u64, u64)>,
    last_memcmp32: Vec<([u8; 32], [u8; 32])>,
    last_acct_idx: Option<usize>,
    tried: HashMap<(u64, usize), HashSet<u64>>,
    solver_rows: Vec<(u64, u64, String, usize)>,
    outcomes: HashMap<String, u64>,
    resume: Vec<String>,
    realize_resume: bool,
    solve_rounds: usize,
}

/// Accounts the runtime owns before any transaction: never overwritten by an input.
fn protected_keys(program: &Address, payer: &Address, svm: &LiteSVM) -> HashSet<[u8; 32]> {
    use solana_sdk_ids::*;
    let mut v: Vec<Address> = vec![
        *program,
        *payer,
        svm.airdrop_pubkey(),
        Address::find_program_address(&[program.as_ref()], &bpf_loader_upgradeable::id()).0,
        system_program::id(),
        native_loader::id(),
        bpf_loader::id(),
        bpf_loader_deprecated::id(),
        bpf_loader_upgradeable::id(),
        loader_v4::id(),
        compute_budget::id(),
        address_lookup_table::id(),
        config::id(),
        vote::id(),
        stake::id(),
        stake::config::id(),
        feature::id(),
        incinerator::id(),
        ed25519_program::id(),
        secp256k1_program::id(),
        secp256r1_program::id(),
        zk_token_proof_program::id(),
        zk_elgamal_proof_program::id(),
        sysvar::id(),
        sysvar::clock::id(),
        sysvar::epoch_rewards::id(),
        sysvar::epoch_schedule::id(),
        sysvar::fees::id(),
        sysvar::instructions::id(),
        sysvar::last_restart_slot::id(),
        sysvar::recent_blockhashes::id(),
        sysvar::rent::id(),
        sysvar::rewards::id(),
        sysvar::slot_hashes::id(),
        sysvar::slot_history::id(),
        sysvar::stake_history::id(),
    ];
    for s in [
        "TokenkegQfeZyiNwAJbNbGKPFXCWuBvf9Ss623VQ5DA",
        "TokenzQdBNbLqP5VEhdkAS6EPFLC1PHnBqCXEpPxuEb",
        "Memo1UhkJRfHyvLMcVucJwxXeuD728EqVDDwQDxFMNo",
        "MemoSq4gqABAXKb96qnH8TysNcWxMyWCqXgDLGmfcHr",
        "ATokenGPvbdGVxr1b2hvZbsiqW5xWH25efTNsLJA8knL",
    ] {
        v.push(addr(s));
    }
    for id in LiteSVM::mainnet_feature_set().active().keys() {
        v.push(*id);
    }
    v.into_iter().map(|a| a.to_bytes()).collect()
}

fn known_keys(program: &Address, payer: &Address) -> Vec<[u8; 32]> {
    let mut v = vec![program.to_bytes(), payer.to_bytes()];
    for s in [
        "11111111111111111111111111111111",
        "TokenkegQfeZyiNwAJbNbGKPFXCWuBvf9Ss623VQ5DA",
        "TokenzQdBNbLqP5VEhdkAS6EPFLC1PHnBqCXEpPxuEb",
        "ATokenGPvbdGVxr1b2hvZbsiqW5xWH25efTNsLJA8knL",
        "SysvarRent111111111111111111111111111111111",
        "SysvarC1ock11111111111111111111111111111111",
        "Sysvar1nstructions1111111111111111111111111",
        "SysvarRecentB1ockHashes11111111111111111111",
        "MemoSq4gqABAXKb96qnH8TysNcWxMyWCqXgDLGmfcHr",
        "ComputeBudget111111111111111111111111111111",
        "So11111111111111111111111111111111111111112",
    ] {
        v.push(addr(s).to_bytes());
    }
    v
}

impl Explorer {
    fn new(elf: &[u8], program: Address, loader: Address, out: PathBuf, seed: u64, cu_limit: u64) -> Self {
        let shared = Arc::new(Mutex::new(Shared {
            target: Some(program),
            edges: vec![0u8; 1 << (EDGE_BITS - 3)],
            ..Default::default()
        }));
        let nesting = LiteSVM::mainnet_feature_set().is_active(&agave_feature_set::raise_cpi_nesting_limit_to_8::ID);
        let budget = ComputeBudget { compute_unit_limit: cu_limit, ..ComputeBudget::new_with_defaults(nesting) };
        let mut svm = LiteSVM::new_debuggable_with_syscalls(
            true,
            vec![("sol_memcmp_".to_string(), <SyscallMemcmpObserved as solana_program_runtime::solana_sbpf::program::BuiltinFunctionDefinition<InvokeContext<'static, 'static>>>::register as solana_program_runtime::invoke_context::BuiltinFunctionRegisterer)],
        )
            .with_sigverify(false)
            .with_blockhash_check(false)
            .with_transaction_history(0)
            .with_log_bytes_limit(Some(4096))
            .with_compute_budget(budget);
        svm.set_invocation_inspect_callback(Tracer(shared.clone()));
        svm.add_program_with_loader(program, elf, loader).expect("program load");
        let mut rng = Rng(seed | 1);
        // A fixed fee payer keeps saved inputs valid across runs.
        let payer = {
            use solana_signer::Signer;
            solana_keypair::Keypair::new_from_array(Sha256::digest(b"neverd sbf-explore realizable fee payer").into()).pubkey()
        };
        svm.set_account(
            payer,
            Account { lamports: 1_000_000_000_000_000, data: vec![], owner: Address::default(), executable: false, rent_epoch: 0 },
        )
        .unwrap();
        let (words, keys) = dictionary(elf);
        let protected = protected_keys(&program, &payer, &svm);
        Explorer {
            svm,
            shared,
            program,
            program_key: program.to_bytes(),
            known: known_keys(&program, &payer),
            payer,
            words,
            keys,
            elf_sha: sha256_hex(elf),
            out,
            rng,
            execs: 0,
            corpus: Vec::new(),
            cu_limit,
            protected,
            last_outcome: String::new(),
            last_keys: Vec::new(),
            last_extra_cmps: Vec::new(),
            last_depth: 0,
            last_near: 0,
            last_logs: Vec::new(),
            last_lr: Vec::new(),
            last_memcmp8: Vec::new(),
            last_cmps: Vec::new(),
            last_memcmp32: Vec::new(),
            last_acct_idx: None,
            tried: HashMap::new(),
            solver_rows: Vec::new(),
            outcomes: HashMap::new(),
            resume: Vec::new(),
            realize_resume: false,
            solve_rounds: 0,
        }
    }

    fn fresh_acct(&mut self) -> Acct {
        let r = self.rng.below(10);
        let owner = match r {
            0..=4 => self.program_key,
            5 => self.known[3],
            6 => self.known[2],
            7 => [0u8; 32],
            _ => self.rng.key(),
        };
        let len = match self.rng.below(8) {
            0 => 0,
            1 => 165,
            2 => 82,
            3 => 8 + self.rng.below(64),
            4 => 1 << (3 + self.rng.below(10)),
            _ => self.rng.below(2048),
        };
        let mut data = vec![0u8; len];
        if len >= 8 && self.rng.chance(1, 2) && !self.words.is_empty() {
            let w = self.words[self.rng.below(self.words.len())];
            data[..8].copy_from_slice(&w.to_le_bytes());
        }
        if (owner == self.known[3] || owner == self.known[4]) && self.rng.chance(3, 4) {
            data = self.token_data();
        } else if owner == self.program_key && self.rng.chance(2, 3) {
            // Borsh and zero-copy layouts decode a zero tail; keep it long.
            let len = [256usize, 1024, 4096, 10240][self.rng.below(4)];
            data.resize(len.max(data.len()), 0);
            let keep = 8.min(data.len());
            for b in data[keep..].iter_mut() {
                *b = 0;
            }
        }
        let mut acct = Acct {
            key: self.rng.key(),
            known: false,
            owner,
            lamports: [1, 1_000_000, 1_000_000_000, 1_000_000_000_000, 1_000_000_000_000_000, 0][self.rng.below(6)],
            data,
            executable: false,
            signer: self.rng.chance(4, 5),
            writable: self.rng.chance(4, 5),
        };
        if acct.signer {
            acct.key = self.rng.signer_key();
        }
        acct
    }

    /// An initialized SPL token account (165 bytes) or mint (82 bytes).
    fn token_data(&mut self) -> Vec<u8> {
        let amount = [0u64, 1, 1_000, 1_000_000_000, u64::MAX / 2][self.rng.below(5)];
        if self.rng.chance(1, 2) {
            let mut d = vec![0u8; 165];
            d[0..32].copy_from_slice(&self.rng.key());
            d[32..64].copy_from_slice(&self.rng.key());
            d[64..72].copy_from_slice(&amount.to_le_bytes());
            d[108] = 1; // initialized
            d
        } else {
            let mut d = vec![0u8; 82];
            d[0..4].copy_from_slice(&1u32.to_le_bytes());
            d[4..36].copy_from_slice(&self.rng.key());
            d[36..44].copy_from_slice(&amount.to_le_bytes());
            d[44] = [0u8, 6, 9][self.rng.below(3)];
            d[45] = 1; // initialized
            d
        }
    }

    fn known_acct(&mut self) -> Acct {
        let key = if self.rng.chance(1, 4) && !self.keys.is_empty() {
            // A program-embedded key: becomes a fresh account with that address.
            let k = self.keys[self.rng.below(self.keys.len())];
            let mut a = self.fresh_acct();
            a.key = k;
            return a;
        } else {
            self.known[self.rng.below(self.known.len())]
        };
        let payer = key == self.payer.to_bytes();
        Acct {
            key,
            known: true,
            owner: [0; 32],
            lamports: 0,
            data: vec![],
            executable: false,
            signer: payer && self.rng.chance(1, 2),
            writable: payer || self.rng.chance(1, 4),
        }
    }

    fn seeds(&mut self) -> Vec<Input> {
        let mut v = vec![Input { data: vec![], accts: vec![] }];
        for tag in 0u8..48 {
            let mut data = vec![0u8; 1 + self.rng.below(64)];
            data[0] = tag;
            let n = self.rng.below(12);
            let accts = (0..n).map(|_| self.fresh_acct()).collect();
            v.push(Input { data, accts });
        }
        let words: Vec<u64> = self.words.iter().copied().filter(|w| w.count_ones() >= 12).collect();
        for w in words.iter().take(512) {
            let mut data = w.to_le_bytes().to_vec();
            data.resize(8 + [16usize, 64, 256, 512][self.rng.below(4)], 0);
            let n = 2 + self.rng.below(14);
            let mut accts: Vec<Acct> = (0..n).map(|_| self.fresh_acct()).collect();
            if self.rng.chance(1, 2) {
                let k = self.known_acct();
                let at = self.rng.below(accts.len() + 1);
                accts.insert(at, k);
            }
            v.push(Input { data, accts });
        }
        v
    }

    fn execute(&mut self, inp: &Input, record: bool) -> (usize, Vec<(u64, u64, usize)>, Vec<(u64, u64)>, Vec<(Vec<[u64; 12]>, Vec<u8>)>) {
        {
            let mut s = self.shared.lock().unwrap();
            s.new_edges = 0;
            s.new_pairs.clear();
            s.cmps.clear();
            s.traces.clear();
            s.record = record;
            s.epoch = s.epoch.wrapping_add(1).max(1);
            s.depth = 0;
            s.near = 0;
        }
        MEMCMP.lock().unwrap().clear();
        let mut set: HashSet<[u8; 32]> = HashSet::new();
        for a in &inp.accts {
            if a.known || self.protected.contains(&a.key) || !set.insert(a.key) {
                continue;
            }
            let _ = self.svm.set_account(
                Address::new_from_array(a.key),
                Account {
                    lamports: a.lamports,
                    data: a.data.clone(),
                    owner: Address::new_from_array(a.owner),
                    executable: a.executable,
                    rent_epoch: 0,
                },
            );
        }
        let metas = inp
            .accts
            .iter()
            .map(|a| AccountMeta { pubkey: Address::new_from_array(a.key), is_signer: a.signer, is_writable: a.writable })
            .collect();
        let ix = Instruction { program_id: self.program, accounts: metas, data: inp.data.clone() };
        let msg = Message::new(&[ix], Some(&self.payer));
        let tx = Transaction::new_unsigned(msg);
        let res = self.svm.send_transaction(tx);
        self.execs += 1;
        let logs = match &res { Ok(m) => &m.logs, Err(e) => &e.meta.logs };
        let tail = logs.iter().rev().find(|l| !l.contains(" consumed ") && !l.ends_with(" success") && !l.contains(" failed: ")).cloned().unwrap_or_default();
        let err = match &res { Ok(_) => String::from("ok"), Err(e) => format!("{:?}", e.err) };
        self.last_outcome = format!("{err} | {tail}");
        self.last_logs = logs.clone();
        self.last_lr.clear();
        self.last_memcmp8.clear();
        self.last_memcmp32.clear();
        self.last_keys.clear();
        let lines: Vec<&str> = logs.iter().map(|l| l.trim_start_matches("Program log: ")).collect();
        let mut extra_cmps = Vec::new();
        for (a, b) in MEMCMP.lock().unwrap().drain(..) {
            if a.len() == 32 {
                let (ka, kb): ([u8; 32], [u8; 32]) = (a[..].try_into().unwrap(), b[..].try_into().unwrap());
                self.last_memcmp32.push((ka, kb));
                self.last_keys.push((ka, kb));
                self.last_keys.push((kb, ka));
            } else if a.len() == 8 {
                let (x, y) = (u64::from_le_bytes(a[..].try_into().unwrap()), u64::from_le_bytes(b[..].try_into().unwrap()));
                self.last_memcmp8.push((x, y));
                extra_cmps.push((x, y));
                extra_cmps.push((y, x));
            }
        }
        self.last_extra_cmps = extra_cmps;
        for w in lines.windows(4) {
            if w[0] == "Left:" && w[2] == "Right:" {
                if let (Ok(a), Ok(b)) = (Address::from_str(w[1].trim()), Address::from_str(w[3].trim())) {
                    if a != b {
                        self.last_keys.push((a.to_bytes(), b.to_bytes()));
                        self.last_lr.push((a.to_bytes(), b.to_bytes()));
                    }
                }
            }
        }
        let mut s = self.shared.lock().unwrap();
        self.last_depth = s.depth;
        self.last_near = s.near;
        (s.new_edges, std::mem::take(&mut s.new_pairs), std::mem::take(&mut s.cmps), std::mem::take(&mut s.traces))
    }

    /// VM address ranges of each instruction account in the serialized input
    /// (aligned loader ABI: header, key, owner, lamports, length, data,
    /// realloc reserve, alignment, rent epoch; duplicates take 8 bytes).
    fn account_ranges(inp: &Input) -> Vec<(u64, u64)> {
        let mut off: u64 = 8;
        let mut out = Vec::new();
        let mut first: HashMap<[u8; 32], usize> = HashMap::new();
        for (i, a) in inp.accts.iter().enumerate() {
            let start = off;
            if first.contains_key(&a.key) {
                off += 8;
            } else {
                first.insert(a.key, i);
                off += 8 + 32 + 32 + 8 + 8 + a.data.len() as u64 + 10240;
                off = (off + 7) & !7;
                off += 8;
            }
            out.push((0x4_0000_0000 + start, 0x4_0000_0000 + off));
        }
        out
    }

    /// Run one input and keep any CALLX pair it reaches for the first time.
    fn solver_step(&mut self, inp: &Input) {
        let (_, new_pairs, cmps, traces) = self.execute(inp, true);
        self.last_cmps = cmps;
        // The last load from an account's serialized range names the account a
        // failing check examined.
        self.last_acct_idx = None;
        if let Some((regs, insns)) = traces.first() {
            let ranges = Self::account_ranges(inp);
            for (row, ins) in regs.iter().zip(insns.chunks(8)).rev() {
                if !matches!(ins[0], 0x61 | 0x69 | 0x71 | 0x79) {
                    continue;
                }
                let src = (ins[1] >> 4) as usize;
                let off = i16::from_le_bytes([ins[2], ins[3]]) as i64;
                let addr = row[src].wrapping_add(off as u64);
                if let Some(i) = ranges.iter().position(|(a, b)| *a <= addr && addr < *b) {
                    self.last_acct_idx = Some(i);
                    break;
                }
            }
        }
        let traces: Vec<_> = if new_pairs.is_empty() { Vec::new() } else { traces };
        if !new_pairs.is_empty() {
            let dir = self.out.clone();
            let names = self.persist(inp, &traces, &new_pairs, &dir);
            let name = names.first().cloned().unwrap_or_default();
            for (s, t, step) in &new_pairs {
                self.solver_rows.push((*s, *t, name.clone(), *step));
            }
        }
    }

    /// (account name, error number, code) of the last Anchor-style error log.
    fn anchor_error(&self) -> Option<(Option<String>, u32, String)> {
        for l in self.last_logs.iter().rev() {
            let l = l.trim_start_matches("Program log: ");
            if !(l.starts_with("AnchorError") || l.starts_with("ProgramError")) || !l.contains("Error Number: ") {
                continue;
            }
            let name = l.split("caused by account: ").nth(1).and_then(|r| r.split(". Error Code: ").next()).map(String::from);
            let code = l.split("Error Code: ").nth(1).and_then(|r| r.split(". Error Number: ").next()).unwrap_or("").to_string();
            let num = l.split("Error Number: ").nth(1).and_then(|r| r.split('.').next()).and_then(|n| n.trim().parse::<u64>().ok()).unwrap_or(0);
            return Some((name, num.min(u32::MAX as u64) as u32, code));
        }
        None
    }

    fn new_solver_account(&mut self) -> Acct {
        Acct {
            key: self.rng.signer_key(),
            known: false,
            owner: self.program_key,
            lamports: 1_000_000_000,
            data: vec![0u8; 1024],
            executable: false,
            signer: true,
            writable: true,
        }
    }

    fn next_choice(&mut self, inp: &Input, j: usize, tag: u64, choices: &[[u8; 32]]) -> Option<[u8; 32]> {
        let disc = u64::from_le_bytes(inp.data[..8].try_into().unwrap()) ^ tag;
        let tried = self.tried.entry((disc, j)).or_default();
        for c in choices {
            let h = u64::from_le_bytes(c[..8].try_into().unwrap());
            if !tried.contains(&h) {
                tried.insert(h);
                return Some(*c);
            }
        }
        None
    }

    /// Replace a key the program compared against a different 32-byte value,
    /// or one 64-bit chunk of a key/token field compared against a constant.
    fn memcmp_repair(&mut self, inp: &mut Input) -> bool {
        if self.chunk_repair(inp) {
            return true;
        }
        let pairs = self.last_memcmp32.clone();
        for (x, y) in pairs {
            for (a, b) in [(x, y), (y, x)] {
                if inp.accts.iter().any(|acct| acct.key == a) && !self.protected.contains(&a) {
                    self.replace_key(inp, a, b);
                    return true;
                }
            }
        }
        false
    }

    fn chunk_repair(&mut self, inp: &mut Input) -> bool {
        let cmps = self.last_cmps.clone();
        let hint = self.last_acct_idx.filter(|j| *j < inp.accts.len());
        let mut order: Vec<usize> = hint.into_iter().collect();
        order.extend((0..inp.accts.len()).filter(|j| Some(*j) != hint));
        // Key chunks first, then token-account mint/owner fields.
        for &j in &order {
            let a = &mut inp.accts[j];
            if a.known || self.protected.contains(&a.key) { continue; }
            for c in 0..4 {
                let cur = u64::from_le_bytes(a.key[c * 8..c * 8 + 8].try_into().unwrap());
                if let Some(&(_, y)) = cmps.iter().find(|(x, y)| *x == cur && *x != *y && y.count_ones() >= 8) {
                    a.key[c * 8..c * 8 + 8].copy_from_slice(&y.to_le_bytes());
                    return true;
                }
            }
        }
        for &j in &order {
            let a = &mut inp.accts[j];
            if a.known || a.data.len() < 64 { continue; }
            for o in (0..64).step_by(8) {
                let cur = u64::from_le_bytes(a.data[o..o + 8].try_into().unwrap());
                if cur == 0 { continue; }
                if let Some(&(_, y)) = cmps.iter().find(|(x, y)| *x == cur && *x != *y && y.count_ones() >= 8) {
                    a.data[o..o + 8].copy_from_slice(&y.to_le_bytes());
                    return true;
                }
            }
        }
        false
    }

    /// Apply the repair the error asks for to account `j`. Returns false when
    /// nothing applicable is known.
    fn repair(&mut self, inp: &mut Input, j: usize, num: u32, code: &str, name: &str) -> bool {
        let lr = self.last_lr.first().copied();
        let m8 = self.last_memcmp8.clone();
        let token = self.known[3];
        let a = &mut inp.accts[j];
        match num {
            3010 | 2002 => { if a.signer { return false; } a.signer = true; }
            2000 => { if a.writable { return false; } a.writable = true; }
            3007 | 2004 if lr.is_none() && !name.to_ascii_lowercase().contains("mint") => {
                let choices = [self.program_key, self.known[3], self.known[4], [0u8; 32]];
                let Some(o) = self.next_choice(inp, j, 0x3007, &choices) else { return false };
                let tok = o == self.known[3] || o == self.known[4];
                let d = if tok { let mut d = vec![0u8; 165]; d[108] = 1; d } else { vec![0u8; 1024] };
                let a = &mut inp.accts[j];
                if a.known { return false; }
                a.owner = o; a.data = d;
            }
            3007 | 2004 => {
                let lname = name.to_ascii_lowercase();
                let fallback = if lname.contains("mint") || lname.contains("vault") || lname.contains("token") { token } else { self.program_key };
                let want = lr.map(|(_, r)| r).unwrap_or(fallback);
                if a.owner == want { return false; }
                a.known = false; a.owner = want;
                if want == token || want == self.known[4] {
                    a.data = if lname.contains("mint") {
                        let mut d = vec![0u8; 82];
                        d[0..4].copy_from_slice(&1u32.to_le_bytes());
                        d[44] = 6;
                        d[45] = 1;
                        d
                    } else {
                        let mut d = vec![0u8; 165];
                        d[108] = 1;
                        d
                    };
                } else if a.data.len() < 8 {
                    a.data.resize(1024, 0);
                }
            }
            3008 if lr.is_none() => {
                let choices = [self.known[3], self.known[4], self.known[2], self.known[5], self.known[10], self.program_key];
                let Some(k) = self.next_choice(inp, j, 0x3008, &choices) else { return false };
                let a = &mut inp.accts[j];
                a.key = k; a.known = true; a.executable = true; a.signer = false; a.data.clear();
            }
            3008 => {
                let Some((_, r)) = lr else { return false };
                if !self.known.contains(&r) { return false; }
                a.key = r; a.known = true; a.signer = false; a.data.clear();
            }
            3009 | 2007 => { return false; }
            3001 | 3002 => {
                if a.known { return false; }
                if a.data.len() < 8 { a.data.resize(1024, 0); }
                let cur = u64::from_le_bytes(a.data[..8].try_into().unwrap());
                let disc = u64::from_le_bytes(inp.data[..8].try_into().unwrap());
                let tried = self.tried.entry((disc, j)).or_default();
                let mut cands: Vec<u64> = m8.iter().filter(|(x, _)| *x == cur).map(|(_, y)| *y).collect();
                for (x, y) in &self.last_cmps {
                    if *x == cur && y.count_ones() >= 12 { cands.push(*y); }
                    if *y == cur && x.count_ones() >= 12 { cands.push(*x); }
                }
                cands.extend(self.words.iter().copied().filter(|w| w.count_ones() >= 12));
                let Some(w) = cands.into_iter().find(|w| *w != cur && !tried.contains(w)) else { return false };
                tried.insert(w);
                let a = &mut inp.accts[j];
                a.data[..8].copy_from_slice(&w.to_le_bytes());
            }
            3003 | 3004 => {
                if a.known || a.data.len() >= 16 * 1024 { return false; }
                let n = (a.data.len() * 2).max(1024);
                a.data.resize(n, 0);
            }
            3012 => { a.known = false; a.owner = self.program_key; a.lamports = 1_000_000_000; if a.data.len() < 8 { a.data.resize(1024, 0); } }
            3015 => {
                let lname = name.to_ascii_lowercase();
                let k = if lname.contains("clock") { self.known[7] } else if lname.contains("instruction") { self.known[8] } else { self.known[6] };
                let a = &mut inp.accts[j];
                if a.key == k { return false; }
                a.key = k; a.known = true; a.signer = false; a.writable = false;
            }
            3011 => { a.known = false; a.owner = [0u8; 32]; a.data.clear(); a.lamports = 1_000_000_000; }
            _ if ((6000..u32::MAX).contains(&num) || (2001..=2099).contains(&num)) && lr.is_none() => {
                return self.memcmp_repair(inp);
            }
            _ if ((2001..=2099).contains(&num) || (6000..u32::MAX).contains(&num)) && lr.is_some() => {
                let (l, r) = lr.unwrap();
                if std::env::var("SOLVER_DEBUG").is_ok() {
                    let hit = inp.accts.iter().position(|x| x.key == l);
                    eprintln!("  lr left={} right={} left_is_key_at={:?}", Address::new_from_array(l), Address::new_from_array(r), hit);
                }
                self.replace_key(inp, l, r);
            }
            _ if code == "InvalidAccountData" || code == "IllegalOwner" || code == "UninitializedAccount" || code == "AccountDataTooSmall" => {
                if a.known { return false; }
                if a.owner != token && a.owner != self.known[4] { a.owner = token; }
                let lname = name.to_ascii_lowercase();
                let mut d = self.token_data();
                if lname.contains("mint") && d.len() != 82 {
                    d = vec![0u8; 82];
                    d[0..4].copy_from_slice(&1u32.to_le_bytes());
                    d[44] = 6;
                    d[45] = 1;
                } else if !lname.contains("mint") && d.len() != 165 {
                    d = vec![0u8; 165];
                    d[108] = 1;
                }
                a.data = d;
            }
            _ => return false,
        }
        true
    }

    /// Error-directed search for account sets that pass Anchor validation for
    /// every instruction discriminator the dispatcher accepts.
    fn anchor_solve(&mut self, rounds: usize) -> Vec<Input> {
        let mut out = Vec::new();
        let words: Vec<u64> = self.words.iter().copied().filter(|w| w.count_ones() >= 12).take(4096).collect();
        let mut discs = Vec::new();
        for w in words {
            let mut data = w.to_le_bytes().to_vec();
            data.resize(520, 0);
            let inp = Input { data, accts: vec![] };
            self.solver_step(&inp);
            if self.last_logs.iter().any(|l| l.starts_with("Program log: Instruction: ")) {
                discs.push(inp);
            }
        }
        for start in discs {
            let mut inp = start;
            let mut names: HashMap<String, usize> = HashMap::new();
            let mut last = String::new();
            let mut stale = 0;
            for _ in 0..rounds {
                self.solver_step(&inp);
                // An `init` target must not exist yet: make it an empty system account.
                if let Some(addr) = self.last_logs.iter().find_map(|l| {
                    if !l.contains("already in use") { return None; }
                    let s = l.split("address: ").nth(1)?;
                    let k = s.split(|c: char| c == ',' || c == ' ' || c == '}').next()?;
                    Address::from_str(k).ok()
                }) {
                    let key = addr.to_bytes();
                    if let Some(a) = inp.accts.iter_mut().find(|a| a.key == key && !a.known) {
                        if !(a.owner == [0u8; 32] && a.lamports == 0 && a.data.is_empty()) {
                            a.owner = [0u8; 32];
                            a.lamports = 0;
                            a.data.clear();
                            out.push(inp.clone());
                            continue;
                        }
                    }
                }
                // System transfers/creations need system-owned, data-free signers.
                if self.last_logs.iter().any(|l| l.contains("`from` must not carry data") || l.contains("Transfer: insufficient lamports")) {
                    let mut changed = false;
                    for a in inp.accts.iter_mut().filter(|a| a.signer && !a.known) {
                        if !a.data.is_empty() || a.owner != [0u8; 32] || a.lamports < 1_000_000_000_000 {
                            a.owner = [0u8; 32];
                            a.data.clear();
                            a.lamports = 1_000_000_000_000;
                            changed = true;
                        }
                    }
                    if changed {
                        out.push(inp.clone());
                        continue;
                    }
                }
                let Some((name, num, code)) = self.anchor_error() else {
                    if std::env::var("SOLVER_DEBUG").is_ok() {
                        let tail = self.last_outcome.chars().take(140).collect::<String>();
                        eprintln!("PASSED disc={:02x?} accts={} outcome={}", &inp.data[..8], inp.accts.len(), tail);
                    }
                    out.push(inp.clone());
                    break;
                };
                if std::env::var("SOLVER_DEBUG").is_ok() {
                    let nj = name.as_ref().and_then(|n| names.get(n)).copied();
                    let own = |j: Option<usize>| j.filter(|j| *j < inp.accts.len()).map(|j| (j, Address::new_from_array(inp.accts[j].owner).to_string()[..6].to_string(), inp.accts[j].data.len()));
                    eprintln!("disc={:02x?} accts={} err={:?}/{}/{} lr={} m8={} named={:?} traced={:?}", &inp.data[..8], inp.accts.len(), name, num, code, self.last_lr.len(), self.last_memcmp8.len(), own(nj), own(self.last_acct_idx));
                }
                let sig = format!("{name:?}/{num}");
                if sig != last { out.push(inp.clone()); stale = 0; } else { stale += 1; }
                last = sig;
                if stale > 40 { break; }
                if num == 101 { break; }
                if num == 102 {
                    let n = (inp.data.len() * 2).min(MAX_DATA);
                    if n == inp.data.len() { break; }
                    inp.data.resize(n, 0);
                    continue;
                }
                if num == 3005 {
                    if inp.accts.len() >= MAX_ACCOUNTS { break; }
                    if let Some(n) = &name { names.entry(n.clone()).or_insert(inp.accts.len()); }
                    let a = self.new_solver_account();
                    inp.accts.push(a);
                    continue;
                }
                let Some(name) = name else {
                    // Unnamed constraint errors: repair the account the check last read.
                    let last = self.last_acct_idx;
                    match last {
                        Some(j) if j < inp.accts.len() && self.repair(&mut inp, j, num, &code, "") => continue,
                        _ => break,
                    }
                };
                let traced = self.last_acct_idx.filter(|j| *j < inp.accts.len());
                if let Some(&j) = names.get(&name) {
                    if j < inp.accts.len() && self.repair(&mut inp, j, num, &code, &name) { continue; }
                    match traced {
                        Some(t) if t != j && self.repair(&mut inp, t, num, &code, &name) => { names.insert(name, t); continue; }
                        _ => break,
                    }
                }
                if let Some(t) = traced {
                    if self.repair(&mut inp, t, num, &code, &name) { names.insert(name, t); continue; }
                }
                // Probe which unassigned account the error names.
                let used: HashSet<usize> = names.values().copied().collect();
                let mut found = None;
                for j in 0..inp.accts.len() {
                    if used.contains(&j) { continue; }
                    let mut trial = inp.clone();
                    if !self.repair(&mut trial, j, num, &code, &name) { continue; }
                    self.solver_step(&trial);
                    let after = self.anchor_error();
                    if std::env::var("SOLVER_DEBUG").is_ok() {
                        eprintln!("  probe j={j} before={name}/{num} after={:?} keys_changed={}", after, trial.accts.iter().zip(inp.accts.iter()).filter(|(x, y)| x.key != y.key).count());
                    }
                    let same = matches!(&after, Some((Some(n2), k2, _)) if *n2 == name && *k2 == num);
                    if !same {
                        found = Some((j, trial));
                        break;
                    }
                }
                match found {
                    Some((j, trial)) => { names.insert(name, j); inp = trial; }
                    None => break,
                }
            }
        }
        out
    }

    fn fixture_json(&self, inp: &Input) -> serde_json::Value {
        let accounts: Vec<serde_json::Value> = inp
            .accts
            .iter()
            .map(|a| {
                serde_json::json!({
                    "key": Address::new_from_array(a.key).to_string(),
                    "known": a.known,
                    "owner": Address::new_from_array(a.owner).to_string(),
                    "lamports": a.lamports,
                    "data": hex::encode(&a.data),
                    "executable": a.executable,
                    "signer": a.signer,
                    "writable": a.writable,
                })
            })
            .collect();
        serde_json::json!({"payer": self.payer.to_string(), "data": hex::encode(&inp.data), "accounts": accounts})
    }

    fn persist(&self, inp: &Input, traces: &[(Vec<[u64; 12]>, Vec<u8>)], pairs: &[(u64, u64, usize)], dir: &Path) -> Vec<String> {
        let tdir = dir.join("traces");
        let fdir = dir.join("fixtures");
        fs::create_dir_all(&tdir).unwrap();
        fs::create_dir_all(&fdir).unwrap();
        let mut names = Vec::new();
        for (regs, insns) in traces {
            let bytes = as_bytes(regs.as_slice());
            let digest = sha256_hex(bytes);
            let base = tdir.join(&digest[..16]);
            fs::write(base.with_extension("regs"), bytes).unwrap();
            fs::write(base.with_extension("insns"), insns).unwrap();
            fs::write(base.with_extension("program_id"), self.program.to_string()).unwrap();
            fs::write(base.with_extension("exec.sha256"), &self.elf_sha).unwrap();
            names.push(digest[..16].to_string());
        }
        let accounts: Vec<serde_json::Value> = inp
            .accts
            .iter()
            .map(|a| {
                serde_json::json!({
                    "key": Address::new_from_array(a.key).to_string(),
                    "known": a.known,
                    "owner": Address::new_from_array(a.owner).to_string(),
                    "lamports": a.lamports,
                    "data": hex::encode(&a.data),
                    "executable": a.executable,
                    "signer": a.signer,
                    "writable": a.writable,
                })
            })
            .collect();
        let fixture = serde_json::json!({
            "schema": 1,
            "program_id": self.program.to_string(),
            "elf_sha256": self.elf_sha,
            "payer": self.payer.to_string(),
            "data": hex::encode(&inp.data),
            "accounts": accounts,
            "runtime": {"litesvm": "0.14.0", "features": "mainnet", "compute_unit_limit": self.cu_limit},
            "traces": names,
            "new_pairs": pairs.iter().map(|(s, t, step)| serde_json::json!([s, t, step])).collect::<Vec<_>>(),
        });
        let body = serde_json::to_vec_pretty(&fixture).unwrap();
        let name = format!("{}.json", &sha256_hex(&body)[..16]);
        fs::write(fdir.join(name), body).unwrap();
        names
    }

    fn mutate(&mut self, parent: usize) -> Input {
        let mut inp = self.corpus[parent].input.clone();
        let outcome = self.corpus[parent].outcome.clone();
        if self.rng.chance(1, 2) {
            if outcome.contains("InstructionDidNotDeserialize") || outcome.contains("InvalidInstructionData") {
                let keep = 8.min(inp.data.len());
                for b in inp.data[keep..].iter_mut() {
                    *b = 0;
                }
                let n = (inp.data.len() * 2).clamp(64, MAX_DATA);
                inp.data.resize(n, 0);
                return inp;
            }
            if outcome.contains("AccountDidNotDeserialize") || outcome.contains("AccountDiscriminatorNotFound")
                || outcome.contains("InvalidAccountData") || outcome.contains("AccountDataTooSmall") {
                if !inp.accts.is_empty() {
                    let i = self.rng.below(inp.accts.len());
                    let a = &mut inp.accts[i];
                    if !a.known {
                        if a.owner == self.known[3] || a.owner == self.known[4] {
                            a.data = self.token_data();
                        } else {
                            let len = [256usize, 1024, 4096, 10240][self.rng.below(4)].max(a.data.len());
                            a.data.resize(len, 0);
                            for b in a.data[8.min(len)..].iter_mut() {
                                *b = 0;
                            }
                        }
                    }
                }
                return inp;
            }
        }
        let rounds = 1 + self.rng.below(4);
        for _ in 0..rounds {
            let cmps_len = self.corpus[parent].cmps.len();
            let keys_len = self.corpus[parent].keys.len();
            match self.rng.below(24) {
                22 if !inp.accts.is_empty() => {
                    let i = self.rng.below(inp.accts.len());
                    let a = &mut inp.accts[i];
                    if !a.known {
                        a.owner = [0u8; 32];
                        a.lamports = 0;
                        a.data.clear();
                        a.executable = false;
                    }
                }
                23 if !inp.accts.is_empty() => {
                    // Replace an account with a runtime-provided program.
                    let i = self.rng.below(inp.accts.len());
                    let k = self.known[self.rng.below(self.known.len())];
                    let a = &mut inp.accts[i];
                    a.key = k;
                    a.known = true;
                    a.signer = k == self.payer.to_bytes();
                }
                20 if keys_len > 0 => {
                    let (a, b) = self.corpus[parent].keys[self.rng.below(keys_len)];
                    self.replace_key(&mut inp, a, b);
                }
                21 if inp.accts.len() >= 2 => {
                    // Point a token account's mint/owner field at another account.
                    let i = self.rng.below(inp.accts.len());
                    let j = self.rng.below(inp.accts.len());
                    let key = inp.accts[j].key;
                    let a = &mut inp.accts[i];
                    if !a.known && a.data.len() == 165 {
                        let at = [0usize, 32][self.rng.below(2)];
                        a.data[at..at + 32].copy_from_slice(&key);
                    } else if !a.known && a.data.len() == 82 {
                        a.data[4..36].copy_from_slice(&key);
                    }
                }
                0..=5 if cmps_len > 0 => {
                    let (a, b) = self.corpus[parent].cmps[self.rng.below(cmps_len)];
                    self.replace_value(&mut inp, a, b);
                }
                6 => {
                    if !inp.data.is_empty() {
                        let i = self.rng.below(inp.data.len());
                        inp.data[i] = self.rng.next() as u8;
                    }
                }
                7 if !self.words.is_empty() => {
                    let w = self.words[self.rng.below(self.words.len())];
                    let width = [1usize, 2, 4, 8][self.rng.below(4)];
                    let at = if self.rng.chance(1, 2) { 0 } else { self.rng.below(inp.data.len() + 1) };
                    if inp.data.len() < at + width {
                        inp.data.resize(at + width, 0);
                    }
                    inp.data[at..at + width].copy_from_slice(&w.to_le_bytes()[..width]);
                }
                8 => {
                    let n = [0usize, 1, 8, 9, 16, 24, 32, 40, 64, 72, 128, 256][self.rng.below(12)];
                    let n = if self.rng.chance(1, 2) { n } else { self.rng.below(MAX_DATA) };
                    inp.data.resize(n.min(MAX_DATA), 0);
                }
                9 if inp.accts.len() < MAX_ACCOUNTS => {
                    let a = if self.rng.chance(1, 3) {
                        self.known_acct()
                    } else if self.rng.chance(1, 4) && !inp.accts.is_empty() {
                        inp.accts[self.rng.below(inp.accts.len())].clone()
                    } else {
                        self.fresh_acct()
                    };
                    let at = self.rng.below(inp.accts.len() + 1);
                    inp.accts.insert(at, a);
                }
                10 if !inp.accts.is_empty() => {
                    let i = self.rng.below(inp.accts.len());
                    inp.accts.remove(i);
                }
                11 if !inp.accts.is_empty() => {
                    let i = self.rng.below(inp.accts.len());
                    let a = &mut inp.accts[i];
                    if !a.known {
                        a.owner = match self.rng.below(5) {
                            0 | 1 => self.program_key,
                            2 => self.known[3],
                            3 => self.known[2],
                            _ => [0u8; 32],
                        };
                    }
                }
                12 if !inp.accts.is_empty() => {
                    let i = self.rng.below(inp.accts.len());
                    let n = match self.rng.below(4) {
                        0 => [0usize, 8, 82, 165, 200, 300, 512, 1024, 4096][self.rng.below(9)],
                        1 if !self.words.is_empty() => (self.words[self.rng.below(self.words.len())] as usize).min(MAX_ACCOUNT_DATA),
                        _ => self.rng.below(4096),
                    };
                    let a = &mut inp.accts[i];
                    if !a.known {
                        a.data.resize(n, 0);
                    }
                }
                13 if !inp.accts.is_empty() && !self.words.is_empty() => {
                    let i = self.rng.below(inp.accts.len());
                    let w = self.words[self.rng.below(self.words.len())];
                    let a = &mut inp.accts[i];
                    if !a.known && a.data.len() >= 8 {
                        let at = if self.rng.chance(1, 2) { 0 } else { self.rng.below(a.data.len() / 8) * 8 };
                        a.data[at..at + 8].copy_from_slice(&w.to_le_bytes());
                    }
                }
                14 if !inp.accts.is_empty() => {
                    let i = self.rng.below(inp.accts.len());
                    let a = &mut inp.accts[i];
                    if self.rng.chance(1, 2) {
                        a.signer = !a.signer;
                    } else {
                        a.writable = !a.writable;
                    }
                }
                15 if !inp.accts.is_empty() => {
                    let i = self.rng.below(inp.accts.len());
                    let a = &mut inp.accts[i];
                    if !a.known && !a.data.is_empty() {
                        let j = self.rng.below(a.data.len());
                        a.data[j] = self.rng.next() as u8;
                    }
                }
                16 if inp.accts.len() >= 2 => {
                    // Reuse one account's key (or key bytes) in another field.
                    let i = self.rng.below(inp.accts.len());
                    let j = self.rng.below(inp.accts.len());
                    let key = inp.accts[j].key;
                    let a = &mut inp.accts[i];
                    if !a.known {
                        match self.rng.below(3) {
                            0 => a.owner = key,
                            _ if a.data.len() >= 32 => {
                                let at = self.rng.below(a.data.len() - 31);
                                let at = if self.rng.chance(1, 2) { at & !7 } else { at };
                                a.data[at..at + 32].copy_from_slice(&key);
                            }
                            _ => {}
                        }
                    }
                }
                17 if !self.corpus.is_empty() => {
                    let other = self.rng.below(self.corpus.len());
                    if self.rng.chance(1, 2) {
                        inp.data = self.corpus[other].input.data.clone();
                    } else {
                        inp.accts = self.corpus[other].input.accts.clone();
                    }
                }
                18 if !inp.accts.is_empty() => {
                    let i = self.rng.below(inp.accts.len());
                    let a = &mut inp.accts[i];
                    if !a.known {
                        a.lamports = [0, 1, 890_880, 1_000_000_000, u64::MAX / 4][self.rng.below(5)];
                    }
                }
                _ => {
                    if !inp.data.is_empty() {
                        let i = self.rng.below(inp.data.len());
                        let bit = self.rng.below(8);
                        inp.data[i] ^= 1 << bit;
                    }
                }
            }
        }
        inp
    }

    /// Replace a logged actual public key with the expected one.
    fn replace_key(&mut self, inp: &mut Input, a: [u8; 32], b: [u8; 32]) {
        let mut hit = false;
        for acct in inp.accts.iter_mut() {
            if acct.key == a {
                acct.key = b;
                // A well-known account (program, sysvar) stays as it is.
                acct.known = self.known.contains(&b);
                if !Address::new_from_array(b).is_on_curve() {
                    acct.signer = false;
                }
                hit = true;
            }
            if !acct.known {
                if acct.owner == a {
                    acct.owner = b;
                    hit = true;
                }
                let mut o = 0;
                while o + 32 <= acct.data.len() {
                    if acct.data[o..o + 32] == a {
                        acct.data[o..o + 32].copy_from_slice(&b);
                        hit = true;
                    }
                    o += 1;
                }
            }
        }
        if !hit && !inp.accts.is_empty() {
            let i = self.rng.below(inp.accts.len());
            inp.accts[i].key = b;
            inp.accts[i].known = self.known.contains(&b);
        }
    }

    /// Input-to-state replacement: wherever the input carries `a`, write `b`.
    fn replace_value(&mut self, inp: &mut Input, a: u64, b: u64) {
        let widths: &[usize] = if a > u32::MAX as u64 || b > u32::MAX as u64 {
            &[8]
        } else if a > 0xffff || b > 0xffff {
            &[4, 8]
        } else if a > 0xff || b > 0xff {
            &[2, 4, 8]
        } else {
            &[1, 2, 4, 8]
        };
        let mut done = false;
        let patch = |buf: &mut Vec<u8>, rng: &mut Rng| {
            for &w in widths {
                let pa = &a.to_le_bytes()[..w];
                let pb = &b.to_le_bytes()[..w];
                if buf.len() < w {
                    continue;
                }
                let hits: Vec<usize> = (0..=buf.len() - w).filter(|&i| &buf[i..i + w] == pa).collect();
                if !hits.is_empty() {
                    let i = hits[rng.below(hits.len())];
                    buf[i..i + w].copy_from_slice(pb);
                    return true;
                }
            }
            false
        };
        // Sizes and counts first: they are not stored as bytes in the input.
        if inp.data.len() as u64 == a && (b as usize) <= MAX_DATA && self.rng.chance(1, 2) {
            inp.data.resize(b as usize, 0);
            return;
        }
        if inp.accts.len() as u64 == a && (b as usize) <= MAX_ACCOUNTS && self.rng.chance(1, 2) {
            while inp.accts.len() < b as usize {
                let f = self.fresh_acct();
                inp.accts.push(f);
            }
            inp.accts.truncate(b as usize);
            return;
        }
        let order = self.rng.below(inp.accts.len() + 1);
        for k in 0..=inp.accts.len() {
            let idx = (order + k) % (inp.accts.len() + 1);
            if idx == inp.accts.len() {
                done = patch(&mut inp.data, &mut self.rng);
            } else {
                let acct = &mut inp.accts[idx];
                if acct.known {
                    continue;
                }
                if acct.data.len() as u64 == a && (b as usize) <= MAX_ACCOUNT_DATA {
                    acct.data.resize(b as usize, 0);
                    done = true;
                } else if acct.lamports == a {
                    acct.lamports = b;
                    done = true;
                } else {
                    let mut key = acct.key.to_vec();
                    let mut owner = acct.owner.to_vec();
                    if patch(&mut acct.data, &mut self.rng) {
                        done = true;
                    } else if patch(&mut owner, &mut self.rng) {
                        acct.owner.copy_from_slice(&owner);
                        done = true;
                    } else if patch(&mut key, &mut self.rng) {
                        acct.key.copy_from_slice(&key);
                        done = true;
                    }
                }
            }
            if done {
                return;
            }
        }
    }

    fn run(&mut self, seconds: u64, max_execs: u64) {
        let started = Instant::now();
        let dir = self.out.clone();
        fs::create_dir_all(&dir).unwrap();
        let mut log = fs::File::create(dir.join("progress.log")).unwrap();
        let mut pair_rows: Vec<(u64, u64, String, usize)> = Vec::new();
        let mut queue: Vec<Input> = self.seeds();
        if self.solve_rounds > 0 {
            let solved = self.anchor_solve(self.solve_rounds);
            let _ = writeln!(log, "solver inputs={} execs={}", solved.len(), self.execs);
            queue.extend(solved);
            pair_rows.extend(std::mem::take(&mut self.solver_rows));
        }
        for line in self.resume.clone() {
            if let Ok(v) = serde_json::from_str::<serde_json::Value>(&line) {
                let (mut inp, old_payer) = input_from_json(&v);
                if self.realize_resume {
                    realize_input(&mut inp, &old_payer.to_bytes(), &self.payer.to_bytes());
                }
                queue.push(inp);
            }
        }
        let mut last_report = Instant::now();
        loop {
            if started.elapsed().as_secs() >= seconds || self.execs >= max_execs {
                break;
            }
            let (inp, parent) = if let Some(i) = queue.pop() {
                (i, None)
            } else if self.corpus.is_empty() {
                (Input { data: vec![], accts: vec![] }, None)
            } else {
                // Favor entries that were picked less often.
                let mut best = self.rng.below(self.corpus.len());
                let deep = self.rng.chance(7, 10);
                for _ in 0..4 {
                    let c = self.rng.below(self.corpus.len());
                    let better = if deep {
                        (self.corpus[c].near, self.corpus[c].depth) > (self.corpus[best].near, self.corpus[best].depth)
                    } else {
                        self.corpus[c].picks < self.corpus[best].picks
                    };
                    if better {
                        best = c;
                    }
                }
                self.corpus[best].picks += 1;
                (self.mutate(best), Some(best))
            };
            let (new_edges, new_pairs, cmps, traces) = self.execute(&inp, false);
            let _ = parent;
            if !new_pairs.is_empty() {
                let names = self.persist(&inp, &traces, &new_pairs, &dir);
                let name = names.first().cloned().unwrap_or_default();
                for (s, t, step) in &new_pairs {
                    pair_rows.push((*s, *t, name.clone(), *step));
                }
            }
            if new_edges > 0 || !new_pairs.is_empty() {
                *self.outcomes.entry(self.last_outcome.clone()).or_insert(0) += 1;
                let keys = std::mem::take(&mut self.last_keys);
                let mut cmps = cmps;
                cmps.extend(std::mem::take(&mut self.last_extra_cmps));
                let depth = self.last_depth;
                let near = self.last_near;
                let outcome = self.last_outcome.clone();
                self.corpus.push(Entry { input: inp, cmps, keys, picks: 0, depth, near, outcome });
            }
            if last_report.elapsed().as_secs() >= 10 {
                last_report = Instant::now();
                let s = self.shared.lock().unwrap();
                let covered = s.pcs.iter().filter(|&&b| b).count();
                let _ = writeln!(
                    log,
                    "t={} execs={} corpus={} pcs={} pairs={} steps={}",
                    started.elapsed().as_secs(),
                    self.execs,
                    self.corpus.len(),
                    covered,
                    s.pairs.len(),
                    s.steps
                );
            }
        }
        let s = self.shared.lock().unwrap();
        let covered = s.pcs.iter().filter(|&&b| b).count();
        let mut csv = String::from("callx_slot,target_slot,trace,first_step\n");
        pair_rows.sort();
        for (sl, t, n, st) in &pair_rows {
            csv.push_str(&format!("{sl},{t},{n},{st}\n"));
        }
        fs::write(dir.join("pairs.csv"), csv).unwrap();
        let mut outcomes: Vec<(&String, &u64)> = self.outcomes.iter().collect();
        outcomes.sort_by(|a, b| b.1.cmp(a.1));
        let text: String = outcomes.iter().map(|(k, v)| format!("{v}\t{k}\n")).collect();
        fs::write(dir.join("outcomes.txt"), text).unwrap();
        let stats = serde_json::json!({
            "program_id": self.program.to_string(),
            "elf_sha256": self.elf_sha,
            "seconds": started.elapsed().as_secs_f64(),
            "execs": self.execs,
            "corpus": self.corpus.len(),
            "covered_slots": covered,
            "text_slots": s.pcs.len(),
            "callx_pairs": s.pairs.len(),
            "dictionary_words": self.words.len(),
            "dictionary_keys": self.keys.len(),
        });
        fs::write(dir.join("stats.json"), serde_json::to_vec_pretty(&stats).unwrap()).unwrap();
        let mut lines = String::new();
        for e in &self.corpus {
            lines.push_str(&serde_json::to_string(&self.fixture_json(&e.input)).unwrap());
            lines.push('\n');
        }
        fs::write(dir.join("corpus.jsonl"), lines).unwrap();
        let covered_bits: Vec<u8> = s.pcs.iter().map(|&b| b as u8).collect();
        fs::write(dir.join("covered.bin"), covered_bits).unwrap();
    }
}

fn load_fixture(path: &Path) -> (Input, Address) {
    let v: serde_json::Value = serde_json::from_slice(&fs::read(path).unwrap()).unwrap();
    input_from_json(&v)
}

/// Make a saved input realizable as a mainnet transaction, as the replayer's
/// --realize does: every signer is a real ed25519 keypair (substituted
/// consistently in keys, owners and data), no account holds more than 10^15
/// lamports, only runtime-provided accounts may be executable, and the saved
/// fee payer becomes the realizable one.
fn realize_input(inp: &mut Input, old_payer: &[u8; 32], payer: &[u8; 32]) {
    use solana_signer::Signer;
    let derive = |k: &[u8; 32]| -> [u8; 32] {
        let mut h = Sha256::new();
        h.update(b"neverd sbf-explore realizable signer");
        h.update(k);
        solana_keypair::Keypair::new_from_array(h.finalize().into()).pubkey().to_bytes()
    };
    let mut map: Vec<([u8; 32], [u8; 32])> = Vec::new();
    for a in &inp.accts {
        if a.signer && !a.known && !map.iter().any(|(o, _)| *o == a.key) {
            map.push((a.key, derive(&a.key)));
        }
    }
    for a in inp.accts.iter_mut() {
        for (old, new) in &map {
            if a.key == *old { a.key = *new; }
            if a.owner == *old { a.owner = *new; }
            let mut o = 0;
            while o + 32 <= a.data.len() {
                if a.data[o..o + 32] == old[..] { a.data[o..o + 32].copy_from_slice(new); }
                o += 1;
            }
        }
        if a.known {
            if a.key != *old_payer && a.key != *payer { a.signer = false; }
        } else {
            a.lamports = a.lamports.min(1_000_000_000_000_000);
            a.executable = false;
        }
        if a.key == *old_payer { a.key = *payer; }
    }
}

fn input_from_json(v: &serde_json::Value) -> (Input, Address) {
    let key = |s: &serde_json::Value| addr(s.as_str().unwrap()).to_bytes();
    let accts = v["accounts"]
        .as_array()
        .unwrap()
        .iter()
        .map(|a| Acct {
            key: key(&a["key"]),
            known: a["known"].as_bool().unwrap(),
            owner: key(&a["owner"]),
            lamports: a["lamports"].as_u64().unwrap(),
            data: hex::decode(a["data"].as_str().unwrap()).unwrap(),
            executable: a["executable"].as_bool().unwrap(),
            signer: a["signer"].as_bool().unwrap(),
            writable: a["writable"].as_bool().unwrap(),
        })
        .collect();
    (
        Input { data: hex::decode(v["data"].as_str().unwrap()).unwrap(), accts },
        addr(v["payer"].as_str().unwrap()),
    )
}

fn main() {
    let args: Vec<String> = std::env::args().collect();
    let mut opts: HashMap<String, String> = HashMap::new();
    let mut i = 1;
    while i < args.len() {
        let k = args[i].trim_start_matches("--").to_string();
        let v = args.get(i + 1).cloned().unwrap_or_default();
        opts.insert(k, v);
        i += 2;
    }
    let get = |k: &str| opts.get(k).cloned().unwrap_or_else(|| panic!("missing --{k}"));
    let elf = fs::read(get("so")).unwrap();
    let program = addr(&get("program-id"));
    let loader = addr(&opts.get("loader").cloned().unwrap_or("BPFLoaderUpgradeab1e11111111111111111111111".into()));
    let out = PathBuf::from(get("out"));
    let seed: u64 = opts.get("seed").map(|s| s.parse().unwrap()).unwrap_or(1);
    let cu: u64 = opts.get("cu").map(|s| s.parse().unwrap()).unwrap_or(1_400_000);
    let mut ex = Explorer::new(&elf, program, loader, out.clone(), seed, cu);
    if let Some(d) = opts.get("disasm") {
        ex.shared.lock().unwrap().dump = Some(PathBuf::from(d));
        let _ = ex.execute(&Input { data: vec![], accts: vec![] }, false);
        return;
    }
    if let Some(f) = opts.get("replay") {
        let (inp, payer) = load_fixture(Path::new(f));
        ex.payer = payer;
        ex.svm
            .set_account(
                payer,
                Account { lamports: 1_000_000_000_000_000, data: vec![], owner: Address::default(), executable: false, rent_epoch: 0 },
            )
            .unwrap();
        let (_, pairs, _, traces) = ex.execute(&inp, true);
        let names = ex.persist(&inp, &traces, &pairs, &out);
        println!("{}", serde_json::json!({"traces": names, "pairs": pairs.iter().map(|(s,t,st)| [*s,*t,*st as u64]).collect::<Vec<_>>()}));
        return;
    }
    if opts.contains_key("realize-resume") {
        ex.realize_resume = true;
    }
    if let Some(k) = opts.get("keep-pcs") {
        ex.shared.lock().unwrap().keep = fs::read(k).unwrap();
    }
    if let Some(r) = opts.get("resume") {
        if let Ok(text) = fs::read_to_string(r) {
            ex.resume = text.lines().map(String::from).collect();
        }
    }
    if let Some(r) = opts.get("anchor-solve") {
        ex.solve_rounds = r.parse().unwrap();
    }
    let seconds: u64 = opts.get("seconds").map(|s| s.parse().unwrap()).unwrap_or(60);
    let max_execs: u64 = opts.get("max-execs").map(|s| s.parse().unwrap()).unwrap_or(u64::MAX);
    ex.run(seconds, max_execs);
}
