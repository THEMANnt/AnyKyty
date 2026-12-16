#include "graphics/guest_gpu/command_processor/pm4Dispatch.h"
#include "graphics/guest_gpu/pm4.h"

#include <cstdint>
#include <cstdio>

extern "C" int RunKytyPm4PrimeUtcl2Test() {
	using namespace Libs::Graphics;
	constexpr uint32_t Header = 0xC0035D00u;
	const uint32_t     opcode = (Header >> 8u) & 0xffu;
	if (opcode != Pm4::IT_PRIME_UTCL2 || KYTY_PM4_LEN(Header) != 5u) {
		std::printf("FAILED: PRIME_UTCL2 header decoding\n");
		return 1;
	}
	if (g_cp_op_func[opcode] == nullptr) {
		std::printf("FAILED: the command processor stops on PRIME_UTCL2\n");
		return 1;
	}
	std::printf("kyty_shim_pm4_prime_utcl2: ok\n");
	return 0;
}
