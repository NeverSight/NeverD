# Hand-derived from-entry witnesses (w1)

Fixtures derived by program semantics from realized mainnet seeds, for the 28 token-swap
curve-calculator dispatches (dexlab, fluxbeam, orca-v2, penguin, saros-amm, stepn).

- `tools/ts.py`: replayer helpers (realize a mainnet fixture into `w1/<program>/seeds/<stem>`,
  derive a fixture with a `derived.parent` link, replay it).
- `tools/recipes.py`: the recipes (`deposit_all_zero`, `deposit_single_zero`, `initialize`,
  `retag`); `tools/runrec.py <program> <recipe> <sites> [seeds]` runs one over the program's
  swap seeds (`FEES=25,10000,5,10000,0,0,20,100` for orca-v2's `initialize`, which also needs
  `NONCE=False`, the default; saros-amm's SwapExactOut is `retag` with `recipes.TAG = 6`).
- `tools/collect.py`: keeps one fixture per open site and writes `w1/<program>/result.json`
  in the steer format.

Verification (realizability lineage, unmodified replayer, frozen worker):

    cd ../concolic && python3 -B verify_hits.py --runs ../witness/w1 --out verify-w1

`rebuild-ledger.sh` picks up `concolic/verify-w1/ledger.jsonl` with the other verified runs.

# Realized-seed witnesses with IDL-guided recipes (w2)

Fixtures derived from realized mainnet seeds for programs whose open sites sit behind instruction
handlers the existing seeds do not exercise. Same realizability rules and verification as w1.

- `tools/idl_fetch.py <program id> <out.json>`: the program's public on-chain Anchor IDL
  (`create_with_seed(find_program_address([], id), "anchor:idl", id)`, zlib JSON); `idl/` keeps
  the copies used (perena). `tools/idl_kinds.py <idl> <names|--all-except names>`: discriminators.
- `../mainnet/kind_collect.py <out> <program> (--addr A ... | --addr-file F) --kinds ...`: mainnet
  instructions of the wanted kinds from the signature history of chosen public addresses (an LP
  mint PDA, a pool's whitelisted adder or owner, position accounts listed by getProgramAccounts on
  their account discriminator). Writes `mainnet/m3`, `m4`, `m5`.
- `tools/ata_sweep.py <program>...`: realization replaces the signer, so token accounts passed as
  the original signer's ATA move to ATA(payer, token program, mint) (Anchor `associated_token`
  constraints, error 2009). Keeps only fixtures that reach an open site.
- `tools/newseeds.py <program> <subdir> <idl>`: realize and replay newly collected fixtures; inner
  instructions get their IDL signer positions marked before `--realize` (written to
  `mainnet/<subdir>s/`, as `signers_trial.py` does), then `ata_fix`.
- `tools/perena_recipes.py <idl>`: `remove_liquidity` + `ata_fix`, then `compound` / `add_liquidity`
  / `remove_all_liquidity` on the same account layout with the pool's `owner` and
  `whitelisted_adder` (data offsets 104 and 72, from the IDL's `StablePool`) set to the payer;
  `swap_exact_out(_hinted)` from `swap_exact_in` seeds.
- `tools/dupsweep.py <program>`: one constructed account listed twice (`dup_of`); measured 0.
- `tools/newseeds.py <program> <subdir> [idl]`: realize + `ata_fix` (+ `pda_fix` with an IDL) the
  fixtures of `mainnet/<subdir>/<program>`, preferring the pre-transaction signer state of
  `mainnet/<subdir>p` (`mainnet/prestate.py`); keeps only fixtures that reach an open site.
- `tools/pda_fix.py`: IDL PDAs seeded by a realized signer move to the realized address and get the
  state of an address never used (system-owned, empty); ATAs of a fresh mint likewise; NFT holder
  token accounts (IDL name contains `nft`) get amount 1. `ata_sweep.fix` skips accounts listed twice.
- `tools/hook_dbc.py`, `tools/hook_dlmm.py` (and `tools/hook_orca.py`, a recorded dead end), with
  `tools/hook_common.py`: a Token-2022 mint gets a TransferHook extension and the hook accounts omit the
  hook program, so `add_extra_accounts_for_execute_cpi` returns `ProgramError::Custom` before any CPI
  and the Anchor entry logs it with `{:?}` and `{}` (the `{:#x}` spec path of `core::fmt::write`).
- `tools/collect2.py <program>...`: one fixture per site, keeps each kept fixture's whole
  derivation chain and the sites an earlier `result.json` recorded, writes `w2/<program>/result.json`.

Probe derivations go to a scratch set (`w2probe`), never into `w2`: a probe identical to a kept
fixture has the same name and would overwrite it.

Verification (always an absolute `--out`; a relative one nests the replay directory and every hit
reads as not reproduced):

    cd ../concolic && python3 -B verify_hits.py --runs "$X/witness/w2" --out "$X/concolic/verify-w2"

# Account-value witnesses (w4)

Fixtures derived from existing realized fixtures by changing the data of constructed, non-signing
accounts so that a logged value takes a form the earlier inputs never produced. Same realizability
rules and verification as w1/w2; probes go to `w4probe`.

- `tools/perena_stables.py <set> <parent stem> <counts> <weights>`: perena `Compound` with more
  stables (`num_stables` at pool data offset 3893; pairs copied cyclically with their own
  `pair_index`; each added stable's remaining accounts are fresh constructed copies, with the pair's
  `x_mint`/`x_vault` and the copied token accounts' mint pointing at them).
- `tools/mutprobe.py <set> <program> <parent> <acct>:<off>:<hex>[+...]...`: account-data mutations of
  a parent fixture (for lifinity-v1, the Pyth price of account 11 set to a whole number, so the
  logged float has a zero part).
- `tools/collect4.py <program>...`: writes `w4/<program>/result.json` from the fixtures kept in
  `w4/<program>/fixtures` (one per open site reached; parents may live in other sets).

    cd ../concolic && python3 -B verify_hits.py --runs "$X/witness/w4" --out "$X/concolic/verify-w4"
