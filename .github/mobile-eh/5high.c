#include <stdint.h>



extern unsigned char neverd_code_sub_1400010C0[] __asm__("sub_1400010C0");
extern unsigned char neverd_code_sub_140001460[] __asm__("sub_140001460");
extern unsigned char neverd_code_sub_14000148C[] __asm__("sub_14000148C");
extern unsigned char neverd_code_sub_140001544[] __asm__("sub_140001544");
extern unsigned char neverd_code_sub_140001554[] __asm__("sub_140001554");
extern unsigned char neverd_code_sub_140002160[] __asm__("sub_140002160");
extern unsigned char neverd_code_sub_140002180[] __asm__("sub_140002180");
static int32_t sub_1400010A0(void*);
static int64_t sub_1400021A0(int64_t, void*);
extern int64_t _CxxThrowException(int64_t, int64_t) __attribute__((noreturn));

#if defined(__cplusplus) || (defined(__STDC_VERSION__) && __STDC_VERSION__ >= 202311L)
#define __NEVERD_WIN64_OPEN(result, name) extern result name(...)
#elif defined(__clang__)
#define __NEVERD_WIN64_OPEN(result, name) extern result name(...) __attribute__((overloadable, enable_if(1, "")))
#elif defined(__GNUC__) && __GNUC__ >= 13
#define __NEVERD_WIN64_OPEN(result, name) __extension__ extern __typeof__(*(result (*)(...))0) name
#else
#define __NEVERD_WIN64_OPEN(result, name) extern result name()
#endif
#define __NEVERD_WIN64_STR_INNER(x) #x
#define __NEVERD_WIN64_STR(x) __NEVERD_WIN64_STR_INNER(x)
__NEVERD_WIN64_OPEN(int64_t, sub_140001000) __asm__(__NEVERD_WIN64_STR(__USER_LABEL_PREFIX__) "sub_140001000");
__NEVERD_WIN64_OPEN(int, sub_140001440) __asm__(__NEVERD_WIN64_STR(__USER_LABEL_PREFIX__) "sub_140001440");
#undef __NEVERD_WIN64_STR
#undef __NEVERD_WIN64_STR_INNER
#undef __NEVERD_WIN64_OPEN


int64_t qword_140005008 = 0x2B992DDFA232;

uint32_t dword_1400050F8;
union g_140003000_bytes_words { uintptr_t w[626]; unsigned char b[5008]; };
extern union g_140003000_bytes_words g_140003000_bytes;

union g_140003000_bytes_words g_140003000_bytes = { .w = {
  0x4312ull, 0x436Cull, 0x4236ull, 0x4250ull, 0x4264ull, 0x4280ull, 0x429Eull, 0x4358ull,
  0x4342ull, 0x4328ull, 0x4222ull, 0x42FCull, 0x42E2ull, 0x42C6ull, 0x42B2ull, 0,
  0x3F2Cull, 0x3F14ull, 0x3F42ull, 0x3F60ull, 0x3EE8ull, 0, 0x3EFEull, 0,
  0x4104ull, 0x4124ull, 0, 0x40EEull, 0, 0x3FE6ull, 0, 0x412Cull,
  0x4148ull, 0x4164ull, 0x40C0ull, 0x4172ull, 0x40B6ull, 0x40ACull, 0x4090ull, 0x409Eull,
  0x407Aull, 0x4072ull, 0x4064ull, 0x4058ull, 0x4036ull, 0x4014ull, 0x3FFAull, 0x3FD6ull,
  0x3FC4ull, 0, 0x3F90ull, 0x3FA2ull, 0x4114ull, 0x4082ull, 0x3FAAull, 0,
  0x1400010B0ull, 0x1400010B0ull, (uintptr_t)&neverd_code_sub_140002160, (uintptr_t)&neverd_code_sub_140002180, (uintptr_t)&neverd_code_sub_140002180, 0, (uintptr_t)&neverd_code_sub_140001554, 0,
  0, (uintptr_t)&neverd_code_sub_14000148C, (uintptr_t)&neverd_code_sub_140001544, 0, 0, 0, 0, 0,
  (uintptr_t)&g_140003000_bytes.b[1152], (uintptr_t)&neverd_code_sub_1400010C0, (uintptr_t)&g_140003000_bytes.b[1272], (uintptr_t)&neverd_code_sub_1400010C0, 0x70204845202B2B43ull, 0x6961662065626F72ull, 0x73656E203A64656Cull, 0x632064253D646574ull,
  0x3D7370756E61656Cull, 0x6874657220646C25ull, 0x672064253D776F72ull, 0x253D646564726175ull, 0xA64ull, 0x70204845202B2B43ull, 0x7361702065626F72ull, 0x646573ull,
  (uintptr_t)&g_140003000_bytes.b[1400], (uintptr_t)&neverd_code_sub_140001460, 0x140005100ull, 0x1400051A0ull, 0xFFFFFFFFFFFFFFFFull, 0xFFFFFFFFFFFFFFFFull, 0x4823D52000000000ull, 0xD00000000ull,
  0x3644000002D0ull, 0x1E44ull, 0x4823D520ull, 0x2400000010ull, 0x211400003914ull, 0, 0x138ull, 0,
  0, 0, 0, 0, 0, 0, 0, 0,
  0, (uintptr_t)&qword_140005008, 0, 0, (uintptr_t)&g_140003000_bytes.b[448], (uintptr_t)&g_140003000_bytes.b[464], 0, 0,
  0x100ull, 0, 0, 0, 0, 0, 0, 0,
  0, 0, 0, 0, 0, 0, (uintptr_t)&g_140003000_bytes.b[1516], 0,
  0, (uintptr_t)&g_140003000_bytes.b[456], (uintptr_t)&g_140003000_bytes.b[472], (uintptr_t)&g_140003000_bytes.b[480], 0x1400056E0ull, 0, 0, 0,
  0x1ull, 0x509800000000ull, 0x3480000034A8ull, 0, 0, 0, 0x34C000000001ull, 0,
  0x34D0ull, 0, 0x5098ull, 0xFFFFFFFF00000000ull, 0x4000000000ull, 0x34A8ull, 0, 0x1ull,
  0x506800000000ull, 0x34F800003520ull, 0, 0, 0, 0x353800000002ull, 0, 0x34D000003550ull,
  0, 0, 0x100005068ull, 0xFFFFFFFF00000000ull, 0x4000000000ull, 0x3520ull, 0, 0x1ull,
  0x50C800000000ull, 0x3578000035A0ull, 0, 0, 0, 0x35B800000001ull, 0, 0x35C8ull,
  0, 0x50C8ull, 0xFFFFFFFF00000000ull, 0x4000000000ull, 0x35A0ull, 0x1800000000ull, 0x360480028002ull, 0x363400000030ull,
  0x10A000000010ull, 0x1127000010A8ull, 0x131E00001187ull, 0x21B3000021A0ull, 0x223000002200ull, 0x22B000002290ull, 0x1000000022D0ull, 0x2190000003A0ull,
  0x167ull, 0x115000001000ull, 0x6E6D24747865742Eull, 0x215000000000ull, 0x7865742E00000040ull, 0x3030246E6D2474ull, 0x19D00002190ull, 0x7824747865742Eull,
  0x1C000003000ull, 0x352461746164692Eull, 0x31C000000000ull, 0x6330302E00000028ull, 0x31E800006766ull, 0x5452432E00000008ull, 0x41435824ull, 0x8000031F0ull,
  0x414358245452432Eull, 0x31F800000041ull, 0x5452432E00000008ull, 0x5A435824ull, 0x800003200ull, 0x414958245452432Eull, 0x320800000000ull, 0x5452432E00000008ull,
  0x4141495824ull, 0x800003210ull, 0x414958245452432Eull, 0x321800000043ull, 0x5452432E00000008ull, 0x5A495824ull, 0x800003220ull, 0x415058245452432Eull,
  0x322800000000ull, 0x5452432E00000008ull, 0x5A505824ull, 0x800003230ull, 0x415458245452432Eull, 0x323800000000ull, 0x5452432E00000008ull, 0x5A545824ull,
  0x24000003240ull, 0x61746164722Eull, 0x16C00003480ull, 0x722461746164722Eull, 0x35EC00000000ull, 0x6164722E00000058ull, 0x6D746C6F76246174ull, 0x364400000064ull,
  0x6164722E000002F4ull, 0x62647A7A7A246174ull, 0x393800000067ull, 0x6374722E00000008ull, 0x41414924ull, 0x800003940ull, 0x5A5A49246374722Eull, 0x394800000000ull,
  0x6374722E00000008ull, 0x41415424ull, 0x800003950ull, 0x5A5A54246374722Eull, 0x395800000000ull, 0x6164782E00000240ull, 0x3B9800006174ull, 0x6164782E000000DCull,
  0x78246174ull, 0xA000003C74ull, 0x322461746164692Eull, 0x3D1400000000ull, 0x6164692E00000014ull, 0x33246174ull, 0x1C000003D28ull, 0x342461746164692Eull,
  0x3EE800000000ull, 0x6164692E000004A6ull, 0x36246174ull, 0x3800005000ull, 0x617461642Eull, 0x9000005038ull, 0x7224617461642Eull, 0x28000050C8ull,
  0x737224617461642Eull, 0x50F000000000ull, 0x7373622E00000610ull, 0x600000000000ull, 0x6164702E00000234ull, 0x700000006174ull, 0x7273722E00000060ull, 0x31302463ull,
  0x18000007060ull, 0x323024637273722Eull, 0x2000000000ull, 0x72CF38D67B033507ull, 0x496F499BDA42CD58ull, 0xE2C81658E865FB3Dull, 0x4823D5204432D853ull, 0,
  0, 0, 0, 0xA641400081401ull, 0x8341400095414ull, 0x1130170105214ull, 0x2060100004213ull, 0x1040130023206ull,
  0x1041900004204ull, 0x20960000A204ull, 0x39A13800003994ull, 0x39D7000039B200ull, 0x10A00A080C00ull, 0xD0000010A00A30C0ull, 0x39C1080604048078ull, 0x39CF0A08000000ull,
  0x503812270200ull, 0x292720000223050ull, 0x2EC000022908011ull, 0x20A1900080269ull, 0x20965006320Aull, 0x39FA39000039ECull, 0x3A13000039FE00ull, 0x202100808067000ull,
  0x170200003A060402ull, 0x2200600000509812ull, 0x45E026A0000ull, 0x5006320A00020A01ull, 0x620400010419ull, 0x3A3000002096ull, 0x3A4200003A3D38ull, 0x8080800003A6900ull,
  0x3A51040202042010ull, 0x3A5C0604000000ull, 0x503812030200ull, 0x38121702000022B0ull, 0x22D050000050ull, 0x21619043E024Aull, 0x13A800110107ull, 0x7300003A80ull,
  0x3A9600003A8D38ull, 0xA080600003AAB00ull, 0x24040000010A0ull, 0x170200003A9E0402ull, 0x21A0500000503812ull, 0x2404CE04DA0000ull, 0x97419000A1901ull, 0x7541900086419ull,
  0xE015321900063419ull, 0x60F0900000001ull, 0x8340F0009640Full, 0x209C700B520Full, 0x159900000002ull, 0x22F70000169Eull, 0x16D20000169Eull, 0x22F7000016E4ull,
  0x206010000169Eull, 0x1020150023206ull, 0x1090100003002ull, 0x4080100006209ull, 0x3002600370047208ull, 0x220400010409ull, 0x10000209Cull, 0x1A85000019FBull,
  0x1A8500002315ull, 0x500200010201ull, 0x9340D00040D01ull, 0x515015006320Dull, 0xB8011500BA3415ull, 0x40A0100005006ull, 0x7006320A0006340Aull, 0x6640F00060F01ull,
  0x700B120F0005340Full, 0x1ull, 0x1ull, 0, 0x3BB800000000ull, 0, 0, 0x3BC800000001ull,
  0, 0x503800000000ull, 0xFFFFFFFF00000000ull, 0x400000000ull, 0, 0, 0x10B000000000ull, 0x3C1000000000ull,
  0, 0, 0x3C2800000002ull, 0x3C50ull, 0, 0x506800000000ull, 0xFFFFFFFF00000000ull, 0x1000000000ull,
  0x1050ull, 0, 0x509800000000ull, 0xFFFFFFFF00000000ull, 0x1000000000ull, 0x1010ull, 0x3DA800000000ull, 0,
  0x308000003F6Aull, 0x3DD8ull, 0x3F7C00000000ull, 0x3EB8000030B0ull, 0, 0x31900000417Eull, 0x3E20ull, 0x419E00000000ull,
  0x3E10000030F8ull, 0, 0x30E8000041C0ull, 0x3E00ull, 0x41E000000000ull, 0x3DE8000030D8ull, 0, 0x30C000004202ull,
  0x3D28ull, 0x438000000000ull, 0x3000ull, 0, 0, 0x4312ull, 0x436Cull, 0x4236ull,
  0x4250ull, 0x4264ull, 0x4280ull, 0x429Eull, 0x4358ull, 0x4342ull, 0x4328ull, 0x4222ull,
  0x42FCull, 0x42E2ull, 0x42C6ull, 0x42B2ull, 0, 0x3F2Cull, 0x3F14ull, 0x3F42ull,
  0x3F60ull, 0x3EE8ull, 0, 0x3EFEull, 0, 0x4104ull, 0x4124ull, 0,
  0x40EEull, 0, 0x3FE6ull, 0, 0x412Cull, 0x4148ull, 0x4164ull, 0x40C0ull,
  0x4172ull, 0x40B6ull, 0x40ACull, 0x4090ull, 0x409Eull, 0x407Aull, 0x4072ull, 0x4064ull,
  0x4058ull, 0x4036ull, 0x4014ull, 0x3FFAull, 0x3FD6ull, 0x3FC4ull, 0, 0x3F90ull,
  0x3FA2ull, 0x4114ull, 0x4082ull, 0x3FAAull, 0, 0x68547878435F0001ull, 0x7065637845776F72ull, 0x6E6F6974ull,
  0x6172467878435F5Full, 0x656C646E6148656Dull, 0x5F5F000800003472ull, 0x6669636570735F43ull, 0x6C646E61685F6369ull, 0x5F5F001B00007265ull, 0x5F746E6572727563ull, 0x6F69747065637865ull,
  0x75635F5F001C006Eull, 0x78655F746E657272ull, 0x5F6E6F6974706563ull, 0x747865746E6F63ull, 0x7465736D656D003Eull, 0x544E555243560000ull, 0x642E303431454D49ull, 0x5552435600006C6Cull,
  0x303431454D49544Eull, 0x6C6C642E315Full, 0x747263615F5F0000ull, 0x6E75665F626F695Full, 0x7374757000930063ull, 0x74735F5F00030000ull, 0x6D6D6F635F6F6964ull, 0x69727066765F6E6Full,
  0x735F00400066746Eull, 0x65746C69665F6865ull, 0x42006578655F72ull, 0x7070615F7465735Full, 0x900657079745Full, 0x6573757465735F5Full, 0x7272656874616D72ull, 0x6E6F635F00180000ull,
  0x6E5F657275676966ull, 0x72615F776F727261ull, 0x695F003300007667ull, 0x7A696C616974696Eull, 0x776F7272616E5F65ull, 0x6E6F7269766E655Full, 0x280000746E656Dull, 0x696E695F7465675Full,
  0x72616E5F6C616974ull, 0x69766E655F776F72ull, 0x746E656D6E6F72ull, 0x7474696E695F0036ull, 0x695F0037006D7265ull, 0x5F6D72657474696Eull, 0x7469786500550065ull, 0x6978655F00230000ull,
  0x7465735F00540074ull, 0x65646F6D665Full, 0x5F5F5F705F5F0004ull, 0x5000063677261ull, 0x72615F5F5F705F5Full, 0x635F001600007667ull, 0x15000074697865ull, 0x746978655F635Full,
  0x73696765725F003Dull, 0x657268745F726574ull, 0x6C61636F6C5F6461ull, 0x6574615F6578655Full, 0x6C6C61635F746978ull, 0x800006B636162ull, 0x746769666E6F635Full, 0x636F6C6461657268ull,
  0x735F001600656C61ull, 0x6D5F77656E5F7465ull, 0x5F5F00010065646Full, 0x6F6D6D6F635F5F70ull, 0x7266001800006564ull, 0x695F003400006565ull, 0x7A696C616974696Eull, 0x746978656E6F5F65ull,
  0x656C6261745Full, 0x73696765725F003Cull, 0x78656E6F5F726574ull, 0x74636E75665F7469ull, 0x635F001E006E6F69ull, 0x69786574615F7472ull, 0x6D72657400670074ull, 0x7061006574616E69ull,
  0x6E69772D736D2D69ull, 0x6474732D7472632Dull, 0x2D312D316C2D6F69ull, 0x7061006C6C642E30ull, 0x6E69772D736D2D69ull, 0x6E75722D7472632Dull, 0x2D316C2D656D6974ull, 0x6C6C642E302D31ull,
  0x772D736D2D697061ull, 0x6D2D7472632D6E69ull, 0x312D316C2D687461ull, 0x6C6C642E302Dull, 0x772D736D2D697061ull, 0x6C2D7472632D6E69ull, 0x316C2D656C61636Full, 0x6C6C642E302D312Dull,
  0x736D2D6970610000ull, 0x7472632D6E69772Dull, 0x316C2D706165682Dull, 0x6C6C642E302D312Dull, 0x436C745205090000ull, 0x6F43657275747061ull, 0x51100747865746Eull, 0x756B6F6F4C6C7452ull,
  0x6F6974636E754670ull, 0x7972746E456Eull, 0x7269566C74520518ull, 0x69776E556C617574ull, 0x6E5505FB0000646Eull, 0x4564656C646E6168ull, 0x6E6F697470656378ull, 0x7265746C6946ull,
  0x686E5574655305B8ull, 0x784564656C646E61ull, 0x466E6F6974706563ull, 0x241007265746C69ull, 0x6572727543746547ull, 0x7365636F7250746Eull, 0x6D72655405D80073ull, 0x6F72506574616E69ull,
  0x3B8000073736563ull, 0x7365636F72507349ull, 0x7574616546726F73ull, 0x6E65736572506572ull, 0x7265755104810074ull, 0x6D726F6672655079ull, 0x6E756F4365636E61ull, 0x6547024200726574ull,
  0x746E657272754374ull, 0x49737365636F7250ull, 0x4374654702460064ull, 0x6854746E65727275ull, 0x644964616572ull, 0x737953746547031Aull, 0x41656D69546D6574ull, 0x6D6954656C694673ull,
  0x74696E49039A0065ull, 0x4C53657A696C6169ull, 0x64616548747369ull, 0x75626544734903B0ull, 0x7365725072656767ull, 0x654702A500746E65ull, 0x48656C75646F4D74ull, 0x57656C646E61ull,
  0x32334C454E52454Bull, 0x6C6C642Eull
} };

#ifndef NEVERD_EH_MSVC_H
#define NEVERD_EH_MSVC_H
#include <stdint.h>
#define NEVERD_EH_MSVC_NONE 0
#define NEVERD_EH_MSVC_FUNCLET 1
#define NEVERD_EH_MSVC_DESTROY 2
#define NEVERD_EH_MSVC_DESTROY_POINTER 3
typedef struct neverd_eh_msvc_unwind {
    intptr_t to_state;
    intptr_t kind;
    void (*action)(void);
    intptr_t object;
} neverd_eh_msvc_unwind;
typedef struct neverd_eh_msvc_handler {
    intptr_t adjectives;
    const char *type;
    intptr_t object;
    uintptr_t (*block)(uintptr_t unused, uintptr_t frame);
    uintptr_t continuations[2];
    intptr_t continuation_count;
} neverd_eh_msvc_handler;
typedef struct neverd_eh_msvc_try {
    intptr_t low, high, catch_high;
    const neverd_eh_msvc_handler *handlers;
    intptr_t count;
} neverd_eh_msvc_try;
typedef struct neverd_eh_msvc_function {
    const neverd_eh_msvc_unwind *unwind;
    intptr_t states;
    const neverd_eh_msvc_try *tries;
    intptr_t try_count;
} neverd_eh_msvc_function;
int neverd_eh_msvc_invoke(void (*thunk)(void *), void *context,
                          const neverd_eh_msvc_function *function,
                          intptr_t state, intptr_t floor, void *frame,
                          uintptr_t *continuation);
typedef struct neverd_eh_msvc_catchable {
    uint32_t properties;
    const char *type;
    int32_t offset, vbtable, vbentry;
    int32_t size;
    void (*copy)(void);
} neverd_eh_msvc_catchable;
typedef struct neverd_eh_msvc_throw {
    uint32_t attributes;
    void (*destroy)(void);
    const neverd_eh_msvc_catchable *types;
    intptr_t count;
    void *built;
} neverd_eh_msvc_throw;
void *neverd_eh_msvc_throw_info(neverd_eh_msvc_throw *info);
#endif
int neverd_eh_msvc_invoke_gs(void (*)(void *), void *, const neverd_eh_msvc_function *, intptr_t, intptr_t, void *, uintptr_t *, const void *, intptr_t, intptr_t);
static const neverd_eh_msvc_catchable sub_1400010F0_eh_throw_140003B98_types[] = {{0x0, ".?AUProbeError@?A0xd48c14b4@@", 0, -1, 0, 4, 0}};
static neverd_eh_msvc_throw sub_1400010F0_eh_throw_140003B98 = {0x0, 0, sub_1400010F0_eh_throw_140003B98_types, 1, 0};
static const neverd_eh_msvc_unwind sub_1400010F0_eh_unwind[] = {{-1, NEVERD_EH_MSVC_NONE, 0, 0}, {0, NEVERD_EH_MSVC_DESTROY, (void (*)(void))sub_1400010A0, 32}, {-1, NEVERD_EH_MSVC_NONE, 0, 0}};
static const neverd_eh_msvc_handler sub_1400010F0_eh_try_0[] = {{0x9, ".?AUProbeError@?A0xd48c14b4@@", 40, (uintptr_t (*)(uintptr_t, uintptr_t))sub_1400021A0, {0x14000115D, 0}, 1}};
static const neverd_eh_msvc_try sub_1400010F0_eh_tries[] = {{0, 1, 2, sub_1400010F0_eh_try_0, 1}};
static const neverd_eh_msvc_function sub_1400010F0_eh = {sub_1400010F0_eh_unwind, 3, sub_1400010F0_eh_tries, 1};
struct sub_1400010F0_eh_call_1 {
    int64_t a0;
};
static void sub_1400010F0_eh_call_1(void *context)
{
    struct sub_1400010F0_eh_call_1 *call = context;
    (void)call;
    sub_140001000(call->a0, 100);
}
struct sub_1400010F0_eh_call_2 {
    int64_t a0;
};
static void sub_1400010F0_eh_call_2(void *context)
{
    struct sub_1400010F0_eh_call_2 *call = context;
    (void)call;
    sub_140001000(call->a0, 0x25);
}
struct sub_1400010F0_eh_call_3 {
    int64_t a0;
};
static void sub_1400010F0_eh_call_3(void *context)
{
    struct sub_1400010F0_eh_call_3 *call = context;
    (void)call;
    _CxxThrowException(call->a0, (uintptr_t)neverd_eh_msvc_throw_info(&sub_1400010F0_eh_throw_140003B98));
}
struct sub_1400010F0_eh_call_4 {
    int64_t a0;
};
static void sub_1400010F0_eh_call_4(void *context)
{
    struct sub_1400010F0_eh_call_4 *call = context;
    (void)call;
    sub_140001440(call->a0);
}


int64_t sub_1400010F0(int32_t arg0) {
    _Alignas(16) struct frame_1400010F0 {
        uint8_t gap0[16];
        uint8_t var_m88[32];
        uint32_t var_m68;
        uint8_t var_m64[12];
        unsigned __int128 var_m58;
        unsigned __int128 var_m48;
        unsigned __int128 var_m38;
        unsigned __int128 var_m28;
        int64_t var_m18;
        uint8_t gap88[24];
        int32_t var_8;
        uint8_t gapA4[4];
    } stack_storage;
    uint32_t t40;
    uint64_t v1;

    stack_storage.var_m18 = qword_140005008 ^ (uintptr_t)&stack_storage.var_m88;
    stack_storage.var_m58 = 0;
    stack_storage.var_m48 = 0;
    stack_storage.var_m38 = 0;
    stack_storage.var_m28 = 0;
    v1 = (uint32_t)(arg0 & 0x3F);
    stack_storage.var_8 = v1;
    *(uint8_t *)((uintptr_t)(((uintptr_t)&stack_storage.var_m88 + v1)) + 0x30) = 5;
    {
        struct sub_1400010F0_eh_call_1 neverd_eh_call = {.a0 = (uintptr_t)&stack_storage.var_m68};
        uintptr_t neverd_eh_continuation;
        if (neverd_eh_msvc_invoke_gs(sub_1400010F0_eh_call_1, &neverd_eh_call, &sub_1400010F0_eh, -1, -1, (void *)((uint8_t *)&stack_storage + 16), &neverd_eh_continuation, &qword_140005008, 112, 0)) {
            switch (neverd_eh_continuation) {
            }
            __builtin_trap(); 
        }
    }
    {
        struct sub_1400010F0_eh_call_2 neverd_eh_call = {.a0 = (uintptr_t)&stack_storage.var_m64};
        uintptr_t neverd_eh_continuation;
        if (neverd_eh_msvc_invoke_gs(sub_1400010F0_eh_call_2, &neverd_eh_call, &sub_1400010F0_eh, -1, -1, (void *)((uint8_t *)&stack_storage + 16), &neverd_eh_continuation, &qword_140005008, 112, 0)) {
            switch (neverd_eh_continuation) {
            }
            __builtin_trap(); 
        }
    }
    
    {
        
        {
            {
                struct sub_1400010F0_eh_call_3 neverd_eh_call = {.a0 = (uintptr_t)&stack_storage.var_m64};
                uintptr_t neverd_eh_continuation;
                if (neverd_eh_msvc_invoke_gs(sub_1400010F0_eh_call_3, &neverd_eh_call, &sub_1400010F0_eh, 1, -1, (void *)((uint8_t *)&stack_storage + 16), &neverd_eh_continuation, &qword_140005008, 112, 0)) {
                    switch (neverd_eh_continuation) {
                    case 0x14000115D: goto L_14000115D;
                    }
                    __builtin_trap(); 
                }
            }
        }
    }
L_14000115D:
    ;
    t40 = stack_storage.var_m68;
    {
        struct sub_1400010F0_eh_call_4 neverd_eh_call = {.a0 = stack_storage.var_m18 ^ (uintptr_t)&stack_storage.var_m88};
        uintptr_t neverd_eh_continuation;
        if (neverd_eh_msvc_invoke_gs(sub_1400010F0_eh_call_4, &neverd_eh_call, &sub_1400010F0_eh, -1, -1, (void *)((uint8_t *)&stack_storage + 16), &neverd_eh_continuation, &qword_140005008, 112, 0)) {
            switch (neverd_eh_continuation) {
            }
            __builtin_trap(); 
        }
    }
    return (int64_t)t40;
}


static int32_t sub_1400010A0(void* arg0) {
    int64_t v0;

    v0 = (uint32_t)dword_1400050F8 + *(uint32_t *)arg0;
    dword_1400050F8 = v0;
    return v0;
}



static int64_t sub_1400021A0(int64_t arg0, void* arg1) {
    uint8_t t24;

    t24 = *(uint8_t *)((uintptr_t)(((uintptr_t)arg1 + (uint64_t)(*(uint32_t *)(arg1 + 0x90)))) + 0x30);
    *(int32_t *)(arg1 + 0x20) = *(uint32_t *)(*(int64_t *)(arg1 + 0x28)) + (uint32_t)t24;
    return 0;
}

