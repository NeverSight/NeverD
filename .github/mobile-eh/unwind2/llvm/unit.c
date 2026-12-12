#include <excpt.h>
#include <stdbool.h>
#include <stdint.h>


uint64_t owned_raise(uint32_t, ...);
uint64_t report_drop(uint64_t, ...);
#error "Microsoft C++ exception dispatch requires an ARM64 funclet bridge"
/* neverd.analysis-only: recovered Windows SEH/C++ as readable C; Microsoft C++ exception dispatch requires an ARM64 funclet bridge. */
/* neverd.exception: encoding=arm64-unpacked, status=complete, personality=__CxxFrameHandler3
 * code=[0x140001600, 0x140001638), unwind=0x14001DC84
 * cxx.format=fh3, states=1, try_blocks=0, ip_states=3
 * cxx.unwind[0]: to_state=-1, kind=direct, action=0x140001638
 * cxx.ip_state[0]: ip=0x140001600, state=-1
 * cxx.ip_state[1]: ip=0x140001614, state=0
 * cxx.ip_state[2]: ip=0x14000161C, state=-1
 */
uint64_t owned_guarded(uint32_t value) {
    uint64_t call0;
    uint64_t call611;

    try {
        call0 = owned_raise(value);
        call611 = report_drop((uint64_t)((uint32_t)(value)));
        return (uint64_t)((uint32_t)((value + 7)));
    } /* unwind cleanup */
}

