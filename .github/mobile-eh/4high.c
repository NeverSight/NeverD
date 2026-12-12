#include <stdint.h>



extern unsigned char neverd_code_sub_1400010C0[] __asm__("sub_1400010C0");
extern unsigned char neverd_code_sub_140001480[] __asm__("sub_140001480");
extern unsigned char neverd_code_sub_1400014AC[] __asm__("sub_1400014AC");
extern unsigned char neverd_code_sub_140001564[] __asm__("sub_140001564");
extern unsigned char neverd_code_sub_140001574[] __asm__("sub_140001574");
extern unsigned char neverd_code_sub_140002180[] __asm__("sub_140002180");
extern unsigned char neverd_code_sub_1400021A0[] __asm__("sub_1400021A0");
static uint64_t sub_1400021B0(int64_t, void*);
static void sub_1400021F0(int64_t, int64_t);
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
__NEVERD_WIN64_OPEN(int64_t, sub_1400010A0) __asm__(__NEVERD_WIN64_STR(__USER_LABEL_PREFIX__) "sub_1400010A0");
__NEVERD_WIN64_OPEN(int, sub_140001460) __asm__(__NEVERD_WIN64_STR(__USER_LABEL_PREFIX__) "sub_140001460");
#undef __NEVERD_WIN64_STR
#undef __NEVERD_WIN64_STR_INNER
#undef __NEVERD_WIN64_OPEN


int64_t qword_140005008 = 0x2B992DDFA232;
union g_140003000_bytes_words { uintptr_t w[664]; unsigned char b[5312]; };
extern union g_140003000_bytes_words g_140003000_bytes;

union g_140003000_bytes_words g_140003000_bytes = { .w = {
  0x4454ull, 0x4362ull, 0x437Cull, 0x4390ull, 0x43ACull, 0x43CAull, 0x43DEull, 0x4498ull,
  0x4484ull, 0x446Eull, 0x434Eull, 0x443Eull, 0x4428ull, 0x440Eull, 0x43F2ull, 0,
  0x406Cull, 0x4054ull, 0x403Eull, 0x4082ull, 0x40A0ull, 0x4028ull, 0, 0x4230ull,
  0x4250ull, 0, 0x421Aull, 0, 0x4112ull, 0, 0x4258ull, 0x4274ull,
  0x4290ull, 0x429Eull, 0x40F0ull, 0x4102ull, 0x41CAull, 0x41E2ull, 0x41ECull, 0x41BCull,
  0x41D8ull, 0x41A6ull, 0x419Eull, 0x4190ull, 0x4184ull, 0x4162ull, 0x4140ull, 0x4126ull,
  0, 0x40D6ull, 0x40CEull, 0x40BCull, 0x4240ull, 0x41AEull, 0, 0x1400010B0ull,
  0x1400010B0ull, (uintptr_t)&neverd_code_sub_140002180, (uintptr_t)&neverd_code_sub_1400021A0, (uintptr_t)&neverd_code_sub_1400021A0, 0, (uintptr_t)&neverd_code_sub_140001574, 0, 0,
  (uintptr_t)&neverd_code_sub_1400014AC, (uintptr_t)&neverd_code_sub_140001564, 0, 0, 0, 0, 0, 0,
  0x819930522ull, 0x300003A14ull, 0x200003A54ull, 0x3000003AD0ull, 0x100000000ull, 0x419930522ull, 0x200003B00ull, 0x200003B20ull,
  0x2800003B70ull, 0x100000000ull, 0x319930522ull, 0x100003BA4ull, 0x200003BBCull, 0x2800003BE8ull, 0x100000000ull, (uintptr_t)&g_140003000_bytes.b[1280],
  (uintptr_t)&neverd_code_sub_1400010C0, (uintptr_t)&g_140003000_bytes.b[1400], (uintptr_t)&neverd_code_sub_1400010C0, 0, 0x70204845202B2B43ull, 0x6961662065626F72ull, 0x73656E203A64656Cull, 0x632064253D646574ull,
  0x3D7370756E61656Cull, 0x6874657220646C25ull, 0x672064253D776F72ull, 0x253D646564726175ull, 0xA64ull, 0x70204845202B2B43ull, 0x7361702065626F72ull, 0x646573ull,
  (uintptr_t)&g_140003000_bytes.b[1528], (uintptr_t)&neverd_code_sub_140001480, 0x140005100ull, 0x1400051A0ull, 0xFFFFFFFFFFFFFFFFull, 0xFFFFFFFFFFFFFFFFull, 0xF7B41D1300000000ull, 0xD00000000ull,
  0x36C4000002D0ull, 0x1EC4ull, 0xF7B41D13ull, 0x2400000010ull, 0x219400003994ull, 0, 0x138ull, 0,
  0, 0, 0, 0, 0, 0, 0, 0,
  0, (uintptr_t)&qword_140005008, 0, 0, (uintptr_t)&g_140003000_bytes.b[440], (uintptr_t)&g_140003000_bytes.b[456], 0, 0,
  0x100ull, 0, 0, 0, 0, 0, 0, 0,
  0, 0, 0, 0, 0, 0, (uintptr_t)&g_140003000_bytes.b[1644], 0,
  0, (uintptr_t)&g_140003000_bytes.b[448], (uintptr_t)&g_140003000_bytes.b[464], (uintptr_t)&g_140003000_bytes.b[472], 0x1400056E0ull, 0, 0, 0,
  0x1ull, 0x509800000000ull, 0x350000003528ull, 0, 0, 0, 0x354000000001ull, 0,
  0x3550ull, 0, 0x5098ull, 0xFFFFFFFF00000000ull, 0x4000000000ull, 0x3528ull, 0, 0x1ull,
  0x506800000000ull, 0x3578000035A0ull, 0, 0, 0, 0x35B800000002ull, 0, 0x3550000035D0ull,
  0, 0, 0x100005068ull, 0xFFFFFFFF00000000ull, 0x4000000000ull, 0x35A0ull, 0, 0x1ull,
  0x50C800000000ull, 0x35F800003620ull, 0, 0, 0, 0x363800000001ull, 0, 0x3648ull,
  0, 0x50C8ull, 0xFFFFFFFF00000000ull, 0x4000000000ull, 0x3620ull, 0x1800000000ull, 0x368480028002ull, 0x36B400000030ull,
  0x10A000000010ull, 0x1133000010A8ull, 0x133E000011A0ull, 0x21C3000021B0ull, 0x224C00002200ull, 0x22C000002277ull, 0x1000000022D7ull, 0x21B0000003C0ull,
  0x14Bull, 0x117000001000ull, 0x6E6D24747865742Eull, 0x217000000000ull, 0x7865742E00000040ull, 0x3030246E6D2474ull, 0x181000021B0ull, 0x7824747865742Eull,
  0x1B800003000ull, 0x352461746164692Eull, 0x31B800000000ull, 0x6330302E00000028ull, 0x31E000006766ull, 0x5452432E00000008ull, 0x41435824ull, 0x8000031E8ull,
  0x414358245452432Eull, 0x31F000000041ull, 0x5452432E00000008ull, 0x5A435824ull, 0x8000031F8ull, 0x414958245452432Eull, 0x320000000000ull, 0x5452432E00000008ull,
  0x4141495824ull, 0x800003208ull, 0x414958245452432Eull, 0x321000000043ull, 0x5452432E00000008ull, 0x5A495824ull, 0x800003218ull, 0x415058245452432Eull,
  0x322000000000ull, 0x5452432E00000008ull, 0x5A505824ull, 0x800003228ull, 0x415458245452432Eull, 0x323000000000ull, 0x5452432E00000010ull, 0x5A545824ull,
  0x2C000003240ull, 0x61746164722Eull, 0x16C00003500ull, 0x722461746164722Eull, 0x366C00000000ull, 0x6164722E00000058ull, 0x6D746C6F76246174ull, 0x36C400000064ull,
  0x6164722E000002F4ull, 0x62647A7A7A246174ull, 0x39B800000067ull, 0x6374722E00000008ull, 0x41414924ull, 0x8000039C0ull, 0x5A5A49246374722Eull, 0x39C800000000ull,
  0x6374722E00000008ull, 0x41415424ull, 0x8000039D0ull, 0x5A5A54246374722Eull, 0x39D800000000ull, 0x6164782E00000318ull, 0x3CF000006174ull, 0x6164782E000000DCull,
  0x78246174ull, 0x8C00003DCCull, 0x322461746164692Eull, 0x3E5800000000ull, 0x6164692E00000018ull, 0x33246174ull, 0x1B800003E70ull, 0x342461746164692Eull,
  0x402800000000ull, 0x6164692E00000492ull, 0x36246174ull, 0x3800005000ull, 0x617461642Eull, 0x9000005038ull, 0x7224617461642Eull, 0x28000050C8ull,
  0x737224617461642Eull, 0x50F000000000ull, 0x7373622E00000610ull, 0x600000000000ull, 0x6164702E00000234ull, 0x700000006174ull, 0x7273722E00000060ull, 0x31302463ull,
  0x18000007060ull, 0x323024637273722Eull, 0x2000000000ull, 0x5094C8DC718D6AA6ull, 0xD1CC5639D4D873F7ull, 0xF97E5C0E2B34FD4Aull, 0xF7B41D1385D82C52ull, 0,
  0, 0, 0, 0xA641400081401ull, 0x8341400095414ull, 0x1130170105214ull, 0x2060100004213ull, 0x1040130023206ull,
  0x10D1900004204ull, 0x20B60000A204ull, 0xFFFFFFFF00003240ull, 0, 0x1000022A0ull, 0x200000000ull, 0x1000022B0ull, 0x400000000ull,
  0x400000000ull, 0xFFFFFFFF00000000ull, 0x200000000ull, 0x600000003ull, 0x3A9000000001ull, 0x500000005ull, 0x100000006ull, 0x3AA4ull,
  0x700000006ull, 0x3AB800000001ull, 0x503800000009ull, 0x220000000028ull, 0x900000038ull, 0x3800005098ull, 0x380000224Cull, 0x40ull,
  0x227700000000ull, 0x38ull, 0x300001233ull, 0x50000222Full, 0x5006320A00020A19ull, 0x3240000020B6ull, 0x820400010D19ull, 0x3268000020B6ull,
  0xFFFFFFFFull, 0, 0, 0xFFFFFFFFull, 0x100000001ull, 0x100000002ull, 0x3B48ull, 0x300000002ull,
  0x3B5C00000001ull, 0x503800000009ull, 0x22C000000000ull, 0x900000038ull, 0x3000005038ull, 0x38000022D7ull, 0x100001268ull, 0x2000022D1ull,
  0x5006320A00020A19ull, 0x3268000020B6ull, 0x13010700022219ull, 0x3290000013C8ull, 0xFFFFFFFF00000083ull, 0, 0xFFFFFFFF000021F0ull, 0,
  0x200000001ull, 0x3BD000000001ull, 0x503800000009ull, 0x21B000000030ull, 0x38ull, 0x100001163ull, 0xFFFFFFFF00001178ull, 0x5006320A00020A19ull,
  0x3290000020B6ull, 0x97419000A1901ull, 0x7541900086419ull, 0xE015321900063419ull, 0x60F0900000001ull, 0x8340F0009640Full, 0x20BC700B520Full, 0x15B900000002ull,
  0x22FB000016BEull, 0x16F2000016BEull, 0x22FB00001704ull, 0x20601000016BEull, 0x1020150023206ull, 0x1090100003002ull, 0x4080100006209ull, 0x3002600370047208ull,
  0x220400010409ull, 0x1000020BCull, 0x1AA500001A1Bull, 0x1AA500002319ull, 0x500200010201ull, 0x9340D00040D01ull, 0x515015006320Dull, 0xB8011500BA3415ull,
  0x40A0100005006ull, 0x7006320A0006340Aull, 0x6640F00060F01ull, 0x700B120F0005340Full, 0x1ull, 0x1ull, 0, 0x3D1000000000ull,
  0, 0, 0x3D2000000001ull, 0, 0x503800000000ull, 0xFFFFFFFF00000000ull, 0x400000000ull, 0,
  0, 0x10B000000000ull, 0x3D6800000000ull, 0, 0, 0x3D8000000002ull, 0x3DA8ull, 0,
  0x506800000000ull, 0xFFFFFFFF00000000ull, 0x1000000000ull, 0x1050ull, 0, 0x509800000000ull, 0xFFFFFFFF00000000ull, 0x1000000000ull,
  0x1010ull, 0x3EF000000000ull, 0, 0x3080000040AAull, 0x3FF8ull, 0x42AA00000000ull, 0x3F6000003188ull, 0,
  0x30F0000042CAull, 0x3F50ull, 0x42EC00000000ull, 0x3F40000030E0ull, 0, 0x30D00000430Cull, 0x3F28ull, 0x432E00000000ull,
  0x3E70000030B8ull, 0, 0x3000000044ACull, 0, 0, 0, 0x4454ull, 0x4362ull,
  0x437Cull, 0x4390ull, 0x43ACull, 0x43CAull, 0x43DEull, 0x4498ull, 0x4484ull, 0x446Eull,
  0x434Eull, 0x443Eull, 0x4428ull, 0x440Eull, 0x43F2ull, 0, 0x406Cull, 0x4054ull,
  0x403Eull, 0x4082ull, 0x40A0ull, 0x4028ull, 0, 0x4230ull, 0x4250ull, 0,
  0x421Aull, 0, 0x4112ull, 0, 0x4258ull, 0x4274ull, 0x4290ull, 0x429Eull,
  0x40F0ull, 0x4102ull, 0x41CAull, 0x41E2ull, 0x41ECull, 0x41BCull, 0x41D8ull, 0x41A6ull,
  0x419Eull, 0x4190ull, 0x4184ull, 0x4162ull, 0x4140ull, 0x4126ull, 0, 0x40D6ull,
  0x40CEull, 0x40BCull, 0x4240ull, 0x41AEull, 0, 0x68547878435F0001ull, 0x7065637845776F72ull, 0xE00006E6F6974ull,
  0x6172467878435F5Full, 0x656C646E6148656Dull, 0x5F5F000800003372ull, 0x6669636570735F43ull, 0x6C646E61685F6369ull, 0x5F5F001B00007265ull, 0x5F746E6572727563ull, 0x6F69747065637865ull,
  0x75635F5F001C006Eull, 0x78655F746E657272ull, 0x5F6E6F6974706563ull, 0x747865746E6F63ull, 0x7465736D656D003Eull, 0x544E555243560000ull, 0x642E303431454D49ull, 0x5F5F000000006C6Cull,
  0x626F695F74726361ull, 0x9300636E75665Full, 0x3000073747570ull, 0x5F6F696474735F5Full, 0x765F6E6F6D6D6F63ull, 0x66746E69727066ull, 0x665F6865735F0040ull, 0x78655F7265746C69ull,
  0x7465735F00420065ull, 0x7079745F7070615Full, 0x65735F5F00090065ull, 0x74616D7265737574ull, 0x18000072726568ull, 0x756769666E6F635Full, 0x6F7272616E5F6572ull, 0x766772615F77ull,
  0x6974696E695F0033ull, 0x616E5F657A696C61ull, 0x766E655F776F7272ull, 0x746E656D6E6F7269ull, 0x7465675F00280000ull, 0x6C616974696E695Full, 0x5F776F7272616E5Full, 0x6D6E6F7269766E65ull,
  0x695F003600746E65ull, 0x6D72657474696Eull, 0x7474696E695F0037ull, 0x5500655F6D7265ull, 0x23000074697865ull, 0x5400746978655Full, 0x6F6D665F7465735Full, 0x5F5F000400006564ull,
  0x636772615F5F5F70ull, 0x5F705F5F00050000ull, 0x766772615F5Full, 0x74697865635F0016ull, 0x655F635F00150000ull, 0x725F003D00746978ull, 0x5F72657473696765ull, 0x6C5F646165726874ull,
  0x6578655F6C61636Full, 0x5F7469786574615Full, 0x6B6361626C6C6163ull, 0x6E6F635F00080000ull, 0x6165726874676966ull, 0x656C61636F6C64ull, 0x6E5F7465735F0016ull, 0x65646F6D5F7765ull,
  0x635F5F705F5F0001ull, 0x65646F6D6D6Full, 0x656572660018ull, 0x6974696E695F0034ull, 0x6E6F5F657A696C61ull, 0x6261745F74697865ull, 0x725F003C0000656Cull, 0x5F72657473696765ull,
  0x665F746978656E6Full, 0x6E6F6974636E75ull, 0x615F7472635F001Eull, 0x67007469786574ull, 0x74616E696D726574ull, 0x736D2D6970610065ull, 0x7472632D6E69772Dull, 0x6C2D6F696474732Dull,
  0x6C642E302D312D31ull, 0x736D2D697061006Cull, 0x7472632D6E69772Dull, 0x656D69746E75722Dull, 0x2E302D312D316C2Dull, 0x2D697061006C6C64ull, 0x632D6E69772D736Dull, 0x2D6874616D2D7472ull,
  0x642E302D312D316Cull, 0x2D69706100006C6Cull, 0x632D6E69772D736Dull, 0x6C61636F6C2D7472ull, 0x302D312D316C2D65ull, 0x706100006C6C642Eull, 0x6E69772D736D2D69ull, 0x6165682D7472632Dull,
  0x302D312D316C2D70ull, 0x50900006C6C642Eull, 0x75747061436C7452ull, 0x7865746E6F436572ull, 0x4C6C745205110074ull, 0x6E754670756B6F6Full, 0x746E456E6F697463ull, 0x7452051800007972ull,
  0x6C6175747269566Cull, 0x646E69776E55ull, 0x646E61686E5505FBull, 0x706563784564656Cull, 0x746C69466E6F6974ull, 0x655305B800007265ull, 0x6C646E61686E5574ull, 0x7470656378456465ull,
  0x65746C69466E6F69ull, 0x4374654702410072ull, 0x7250746E65727275ull, 0x5D800737365636Full, 0x74616E696D726554ull, 0x737365636F725065ull, 0x7250734903B80000ull, 0x46726F737365636Full,
  0x7250657275746165ull, 0x48100746E657365ull, 0x7265507972657551ull, 0x65636E616D726F66ull, 0x7265746E756F43ull, 0x7275437465470242ull, 0x636F7250746E6572ull, 0x246006449737365ull,
  0x6572727543746547ull, 0x646165726854746Eull, 0x6547031A00006449ull, 0x546D657473795374ull, 0x6C69467341656D69ull, 0x39A00656D695465ull, 0x696C616974696E49ull, 0x487473694C53657Aull,
  0x734903B000646165ull, 0x7265676775626544ull, 0x746E6573657250ull, 0x646F4D74654702A5ull, 0x6C646E6148656C75ull, 0x4E52454B00005765ull, 0x6C6C642E32334C45ull, 0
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
static const neverd_eh_msvc_catchable sub_1400010F0_eh_throw_140003CF0_types[] = {{0x0, ".?AUProbeError@?A0xd48c14b4@@", 0, -1, 0, 4, 0}};
static neverd_eh_msvc_throw sub_1400010F0_eh_throw_140003CF0 = {0x0, 0, sub_1400010F0_eh_throw_140003CF0_types, 1, 0};
static const neverd_eh_msvc_unwind sub_1400010F0_eh_unwind[] = {{-1, NEVERD_EH_MSVC_NONE, 0, 0}, {0, NEVERD_EH_MSVC_FUNCLET, (void (*)(void))sub_1400021F0, 0}, {-1, NEVERD_EH_MSVC_NONE, 0, 0}};
static const neverd_eh_msvc_handler sub_1400010F0_eh_try_0[] = {{0x9, ".?AUProbeError@?A0xd48c14b4@@", 48, (uintptr_t (*)(uintptr_t, uintptr_t))sub_1400021B0, {0, 0}, 0}};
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
    _CxxThrowException(call->a0, (uintptr_t)neverd_eh_msvc_throw_info(&sub_1400010F0_eh_throw_140003CF0));
}
struct sub_1400010F0_eh_call_4 {
    int64_t a0;
};
static void sub_1400010F0_eh_call_4(void *context)
{
    struct sub_1400010F0_eh_call_4 *call = context;
    (void)call;
    sub_140001460(call->a0);
}


int64_t sub_1400010F0(int32_t arg0) {
    _Alignas(16) struct frame_1400010F0 {
        uint8_t gap0[16];
        uint8_t var_m98[32];
        uint32_t var_m78;
        uint8_t var_m74[4];
        uint64_t var_m70;
        uint8_t gap40[16];
        unsigned __int128 var_m58;
        unsigned __int128 var_m48;
        unsigned __int128 var_m38;
        unsigned __int128 var_m28;
        int64_t var_m18;
        uint8_t gap98[24];
        int32_t var_8;
        uint8_t gapB4[4];
    } stack_storage;
    uint32_t t41;
    uint64_t v1;

    stack_storage.var_m70 = -2;
    stack_storage.var_m18 = qword_140005008 ^ (uintptr_t)&stack_storage.var_m98;
    stack_storage.var_m58 = 0;
    stack_storage.var_m48 = 0;
    stack_storage.var_m38 = 0;
    stack_storage.var_m28 = 0;
    v1 = (uint32_t)(arg0 & 0x3F);
    stack_storage.var_8 = v1;
    *(uint8_t *)((uintptr_t)(((uintptr_t)&stack_storage.var_m98 + v1)) + 0x40) = 5;
    {
        struct sub_1400010F0_eh_call_1 neverd_eh_call = {.a0 = (uintptr_t)&stack_storage.var_m78};
        uintptr_t neverd_eh_continuation;
        if (neverd_eh_msvc_invoke_gs(sub_1400010F0_eh_call_1, &neverd_eh_call, &sub_1400010F0_eh, -1, -1, (void *)((uint8_t *)&stack_storage + 16), &neverd_eh_continuation, &qword_140005008, 128, 0)) {
            switch (neverd_eh_continuation) {
            }
            __builtin_trap(); 
        }
    }
    {
        struct sub_1400010F0_eh_call_2 neverd_eh_call = {.a0 = (uintptr_t)&stack_storage.var_m74};
        uintptr_t neverd_eh_continuation;
        if (neverd_eh_msvc_invoke_gs(sub_1400010F0_eh_call_2, &neverd_eh_call, &sub_1400010F0_eh, -1, -1, (void *)((uint8_t *)&stack_storage + 16), &neverd_eh_continuation, &qword_140005008, 128, 0)) {
            switch (neverd_eh_continuation) {
            }
            __builtin_trap(); 
        }
    }
    
    {
        
        {
            {
                struct sub_1400010F0_eh_call_3 neverd_eh_call = {.a0 = (uintptr_t)&stack_storage.var_m74};
                uintptr_t neverd_eh_continuation;
                if (neverd_eh_msvc_invoke_gs(sub_1400010F0_eh_call_3, &neverd_eh_call, &sub_1400010F0_eh, 1, -1, (void *)((uint8_t *)&stack_storage + 16), &neverd_eh_continuation, &qword_140005008, 128, 0)) {
                    switch (neverd_eh_continuation) {
                    case 0x140001169: goto L_140001169;
                    }
                    __builtin_trap(); 
                }
            }
        }
    }
L_140001169:
    ;
    t41 = stack_storage.var_m78;
    {
        struct sub_1400010F0_eh_call_4 neverd_eh_call = {.a0 = stack_storage.var_m18 ^ (uintptr_t)&stack_storage.var_m98};
        uintptr_t neverd_eh_continuation;
        if (neverd_eh_msvc_invoke_gs(sub_1400010F0_eh_call_4, &neverd_eh_call, &sub_1400010F0_eh, -1, -1, (void *)((uint8_t *)&stack_storage + 16), &neverd_eh_continuation, &qword_140005008, 128, 0)) {
            switch (neverd_eh_continuation) {
            }
            __builtin_trap(); 
        }
    }
    return (int64_t)t41;
}



static uint64_t sub_1400021B0(int64_t arg0, void* arg1) {
    uint32_t t21;
    uint32_t t21_1;
    uint8_t t24;
    int64_t t8_1;

    t21 = *(uint32_t *)(arg1 + 0xA0);
    t24 = *(uint8_t *)((uintptr_t)(((uintptr_t)arg1 + (uint64_t)t21)) + 0x40);
    t8_1 = *(int64_t *)(arg1 + 0x30);
    t21_1 = *(uint32_t *)t8_1;
    *(int32_t *)(arg1 + 0x20) = t21_1 + (uint32_t)t24;
    return 0x140001169;
}


static void sub_1400021F0(int64_t arg0, int64_t arg1) {
    sub_1400010A0((uint64_t)arg1 + 0x20);
    return;
}

