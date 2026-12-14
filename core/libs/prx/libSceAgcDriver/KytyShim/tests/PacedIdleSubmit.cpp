#include "TestVulkanDevice.h"
#include "common/emulatorConfig.h"
#include "common/threads.h"
#include "common/timer.h"
#include "graphics/guest_gpu/command_processor/commandProcessor.h"
#include "graphics/guest_gpu/graphicsRun.h"
#include "graphics/guest_gpu/pm4.h"
#include "graphics/host_gpu/graphicContext.h"
#include "graphics/host_gpu/renderer/cache/bufferCache.h"
#include "graphics/host_gpu/renderer/commandScheduler.h"
#include "graphics/host_gpu/renderer/renderContext.h"
#include "graphics/shader/shader.h"
#include "prx/libkernel/include/Api.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <span>
#include <stdexcept>
#include <thread>
#include <vector>

using namespace Libs::Graphics;

namespace Libs::Graphics {

struct BufferCacheTestAccess {
	static void DiscardGpuWrites(BufferCache& cache, uint64_t address, uint64_t size) {
		cache.DiscardGpuWrites(address, size);
	}
};

}

namespace {

constexpr uint32_t DispatchDirectOpcode = Pm4::IT_DISPATCH_DIRECT;
constexpr uint32_t SetShRegOpcode       = Pm4::IT_SET_SH_REG;
constexpr uint32_t Format32UInt         = 20u;
constexpr uint32_t VSharpControl        = (0x01016facu & ~(0x7fu << 12u)) | (Format32UInt << 12u) | (3u << 28u);

void Require(bool passed, const char* description) {
	if (!passed) {
		throw std::runtime_error(description);
	}
}

template <typename Fn>
struct ScopeExit {
	Fn fn;
	~ScopeExit() { fn(); }
};

template <typename Pred>
bool WaitUntil(Pred&& pred, int timeout_ms) {
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
	while (std::chrono::steady_clock::now() < deadline) {
		if (pred()) {
			return true;
		}
		std::this_thread::yield();
	}
	return pred();
}

uint32_t Low32(uint64_t value) { return static_cast<uint32_t>(value); }
uint32_t High32(uint64_t value) { return static_cast<uint32_t>(value >> 32u); }

std::array<uint32_t, 5> MakeStoreShader(uint32_t value) {
	return {
	    0x7e0002ffu, value,
	    0xe0700000u, 0x80000000u,
	    0xbf810000u,
	};
}

void AppendCsSetupAndDispatch(std::vector<uint32_t>& cmd, uint64_t code_addr, uint64_t dst_addr, uint32_t dst_size,
                              uint32_t group_x = 1u) {
	cmd.push_back(KYTY_PM4(4, SetShRegOpcode, 0));
	cmd.push_back(0x20cu);
	cmd.push_back(Low32(code_addr >> 8u));
	cmd.push_back(Low32(code_addr >> 40u));
	cmd.push_back(KYTY_PM4(3, SetShRegOpcode, 0));
	cmd.push_back(0x212u);
	cmd.push_back(0u);
	cmd.push_back(KYTY_PM4(3, SetShRegOpcode, 0));
	cmd.push_back(0x213u);
	cmd.push_back(4u << 1u);
	cmd.push_back(KYTY_PM4(5, SetShRegOpcode, 0));
	cmd.push_back(0x207u);
	cmd.push_back(1u);
	cmd.push_back(1u);
	cmd.push_back(1u);
	cmd.push_back(KYTY_PM4(6, SetShRegOpcode, 0));
	cmd.push_back(0x240u);
	cmd.push_back(Low32(dst_addr));
	cmd.push_back(High32(dst_addr) & 0xffffu);
	cmd.push_back(dst_size);
	cmd.push_back(VSharpControl);
	cmd.push_back(KYTY_PM4(5, DispatchDirectOpcode, 0));
	cmd.push_back(group_x);
	cmd.push_back(1u);
	cmd.push_back(1u);
	cmd.push_back(0x41u);
}

uint32_t ReadGuestWord(BufferCache& buffers, uint64_t address) {
	if (buffers.MayBeGpuModified(address, sizeof(uint32_t)) &&
	    buffers.IsRegionGpuModified(address, sizeof(uint32_t))) {
		buffers.ReadMemory(address, sizeof(uint32_t));
	}
	uint32_t value = 0;
	std::memcpy(&value, reinterpret_cast<const void*>(address), sizeof(value));
	return value;
}

const char* ProbeIdleFlushDispatchesWithoutExplicitFlush(GraphicContext& graphics) {
	constexpr uint64_t Page   = 0x4000;
	constexpr uint32_t Magic1 = 0x13572468u;
	constexpr uint32_t Magic2 = 0x24681357u;
	void* guest = nullptr;
	Require(sceKernelMapFlexibleMemory(&guest, 3 * Page, 0x03, 0) == 0 && guest != nullptr,
	        "could not map flexible memory for idle-flush test");
	const auto base      = reinterpret_cast<uint64_t>(guest);
	const auto code1     = base;
	const auto code2     = base + 0x100u;
	const auto dst_addr  = base + Page;
	const auto scratch   = base + 2 * Page;
	const ScopeExit cleanup {[&] { (void)sceKernelMunmap(base, 3 * Page); }};

	const auto shader1 = MakeStoreShader(Magic1);
	const auto shader2 = MakeStoreShader(Magic2);
	std::memcpy(reinterpret_cast<void*>(code1), shader1.data(), sizeof(shader1));
	std::memcpy(reinterpret_cast<void*>(code2), shader2.data(), sizeof(shader2));
	ShaderMapUserData(code1, {.type = Prospero::ShaderBinaryType::kCs,
	                          .code_size_bytes = static_cast<uint32_t>(sizeof(shader1))});
	ShaderMapUserData(code2, {.type = Prospero::ShaderBinaryType::kCs,
	                          .code_size_bytes = static_cast<uint32_t>(sizeof(shader2))});
	std::memset(reinterpret_cast<void*>(dst_addr), 0, Page);
	std::memset(reinterpret_cast<void*>(scratch), 0, Page);

	std::vector<uint32_t> cmd1;
	AppendCsSetupAndDispatch(cmd1, code1, dst_addr, 16u);
	std::vector<uint32_t> cmd2;
	AppendCsSetupAndDispatch(cmd2, code2, dst_addr, 16u);

	const char* failure = nullptr;
	{
		RenderContext renderer(graphics);
		renderer.InitializeGpu(nullptr);
		auto& gpu       = renderer.GetGpu();
		auto& scheduler = renderer.GetCommandScheduler();
		auto& master    = scheduler.GetMasterSemaphore();
		auto& buffers   = renderer.GetBufferCache();
		const ScopeExit shutdown_guard {[&] {
			gpu.WaitForIdle();
			BufferCacheTestAccess::DiscardGpuWrites(buffers, base, 3 * Page);
			renderer.ShutdownGpu();
		}};

		gpu.SendCommandSync([&] {
			CommandProcessor cp(renderer, 0);
			cp.Reset();
			cp.BufferInit();

			{
				Pm4Execution exec;
				Require(cp.Process(exec, cmd1) == Pm4ProcessResult::Complete, "warmup dispatch failed");
			}
			scheduler.Finish();
			std::this_thread::sleep_for(std::chrono::milliseconds(2));

			std::memset(reinterpret_cast<void*>(dst_addr), 0, sizeof(uint32_t));
			const auto tick_before = scheduler.CurrentTick();
			{
				Pm4Execution exec;
				Require(cp.Process(exec, cmd1) == Pm4ProcessResult::Complete, "single dispatch failed");
			}
			if (scheduler.CurrentTick() != tick_before) {
				failure = "single dispatch triggered an immediate 1-op micro-flush";
			}

			for (uint32_t i = 0; i < 7u && failure == nullptr; i++) {
				Pm4Execution exec;
				Require(cp.Process(exec, cmd1) == Pm4ProcessResult::Complete, "batch dispatch failed");
			}
			if (failure == nullptr && scheduler.CurrentTick() != tick_before + 1) {
				failure = "8 recorded dispatches did not flush when GPU was idle";
			}
			if (failure == nullptr) {
				const bool completed = WaitUntil([&] {
					master.Refresh();
					return master.IsFree(tick_before);
				}, 2000);
				if (!completed) {
					failure = "flushed batch did not complete on GPU without explicit Finish";
				} else if (ReadGuestWord(buffers, dst_addr) != Magic1) {
					failure = "GPU execution after paced idle flush did not write expected Magic1";
				}
			}

			if (failure == nullptr) {
				std::this_thread::sleep_for(std::chrono::milliseconds(2));
				const auto tick_hold = scheduler.CurrentTick();
				{
					Pm4Execution exec;
					Require(cp.Process(exec, cmd2) == Pm4ProcessResult::Complete, "hold first dispatch failed");
				}
				if (scheduler.CurrentTick() != tick_hold) {
					failure = "first op of MaxHoldNs check flushed prematurely";
				} else {
					std::this_thread::sleep_for(std::chrono::milliseconds(2));
					{
						Pm4Execution exec;
						Require(cp.Process(exec, cmd2) == Pm4ProcessResult::Complete, "hold second dispatch failed");
					}
					if (scheduler.CurrentTick() != tick_hold + 1) {
						failure = "dispatches older than MaxHoldNs did not flush when GPU was idle";
					} else {
						const bool completed = WaitUntil([&] {
							master.Refresh();
							return master.IsFree(tick_hold);
						}, 2000);
						if (!completed || ReadGuestWord(buffers, dst_addr) != Magic2) {
							failure = "MaxHoldNs idle flush did not complete Magic2 on GPU";
						}
					}
				}
			}
		});
	}
	return failure;
}

const char* ProbePacingAndNoWorkSuppression(GraphicContext& graphics) {
	constexpr uint64_t Page  = 0x4000;
	constexpr uint32_t Magic = 0xCAFEBABEu;
	void* guest = nullptr;
	Require(sceKernelMapFlexibleMemory(&guest, 2 * Page, 0x03, 0) == 0 && guest != nullptr,
	        "could not map flexible memory for pacing test");
	const auto base     = reinterpret_cast<uint64_t>(guest);
	const auto code     = base;
	const auto dst_addr = base + Page;
	const ScopeExit cleanup {[&] { (void)sceKernelMunmap(base, 2 * Page); }};

	const auto shader = MakeStoreShader(Magic);
	std::memcpy(reinterpret_cast<void*>(code), shader.data(), sizeof(shader));
	ShaderMapUserData(code, {.type = Prospero::ShaderBinaryType::kCs,
	                         .code_size_bytes = static_cast<uint32_t>(sizeof(shader))});
	std::memset(reinterpret_cast<void*>(dst_addr), 0, Page);

	std::vector<uint32_t> cmd_work;
	AppendCsSetupAndDispatch(cmd_work, code, dst_addr, 16u, 1u);
	std::vector<uint32_t> cmd_zero;
	AppendCsSetupAndDispatch(cmd_zero, code, dst_addr, 16u, 0u);

	const char* failure = nullptr;
	{
		RenderContext renderer(graphics);
		renderer.InitializeGpu(nullptr);
		auto& gpu       = renderer.GetGpu();
		auto& scheduler = renderer.GetCommandScheduler();
		auto& master    = scheduler.GetMasterSemaphore();
		auto& buffers   = renderer.GetBufferCache();

		const vk::SemaphoreTypeCreateInfo sem_type {.semaphoreType = vk::SemaphoreType::eTimeline};
		const vk::SemaphoreCreateInfo     sem_info {.pNext = &sem_type};
		vk::Semaphore                     gate_sem {};
		Require(graphics.device.createSemaphore(&sem_info, nullptr, &gate_sem) == vk::Result::eSuccess,
		        "could not create timeline gate semaphore");
		bool sem_signaled = false;
		const ScopeExit shutdown_guard {[&] {
			if (!sem_signaled) {
				sem_signaled = true;
				const vk::SemaphoreSignalInfo sig {.semaphore = gate_sem, .value = 1};
				(void)graphics.device.signalSemaphore(sig);
			}
			gpu.WaitForIdle();
			BufferCacheTestAccess::DiscardGpuWrites(buffers, base, 2 * Page);
			renderer.ShutdownGpu();
			graphics.device.destroySemaphore(gate_sem);
		}};

		gpu.SendCommandSync([&] {
			CommandProcessor cp(renderer, 0);
			cp.Reset();
			cp.BufferInit();

			{
				Pm4Execution exec;
				Require(cp.Process(exec, cmd_work) == Pm4ProcessResult::Complete, "warmup dispatch failed");
			}
			scheduler.Finish();
			std::this_thread::sleep_for(std::chrono::milliseconds(2));

			const auto tick0 = scheduler.CurrentTick();
			for (uint32_t i = 0; i < 20u; i++) {
				cp.EmitHostCommand([] {});
			}
			for (uint32_t i = 0; i < 20u; i++) {
				Pm4Execution exec;
				Require(cp.Process(exec, cmd_zero) == Pm4ProcessResult::Complete, "zero-sized dispatch failed");
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(2));
			for (uint32_t i = 0; i < 2u; i++) {
				Pm4Execution exec;
				Require(cp.Process(exec, cmd_zero) == Pm4ProcessResult::Complete, "zero-sized dispatch 2 failed");
			}
			if (scheduler.CurrentTick() != tick0) {
				failure = "callbacks or zero-sized dispatches triggered an empty idle flush";
			}

			if (failure == nullptr) {
				{
					Pm4Execution exec;
					Require(cp.Process(exec, cmd_work) == Pm4ProcessResult::Complete, "gated dispatch failed");
				}
				const auto gated_tick = scheduler.CurrentTick();
				SubmitInfo submit;
				submit.AddWait(gate_sem, 1u);
				scheduler.Flush(submit);
				Require(WaitUntil([&] { return scheduler.SubmittedTick() >= gated_tick; }, 2000),
				        "gated tick was not submitted");
				std::this_thread::sleep_for(std::chrono::milliseconds(2));

				const auto tick_busy = scheduler.CurrentTick();
				for (uint32_t i = 0; i < 16u; i++) {
					Pm4Execution exec;
					Require(cp.Process(exec, cmd_work) == Pm4ProcessResult::Complete, "busy dispatch failed");
				}
				std::this_thread::sleep_for(std::chrono::milliseconds(2));
				for (uint32_t i = 0; i < 8u; i++) {
					Pm4Execution exec;
					Require(cp.Process(exec, cmd_work) == Pm4ProcessResult::Complete, "busy dispatch 2 failed");
				}
				if (scheduler.CurrentTick() != tick_busy) {
					failure = "idle flush fired while previous GPU submission was still busy";
				} else {
					sem_signaled = true;
					const vk::SemaphoreSignalInfo sig {.semaphore = gate_sem, .value = 1};
					Require(graphics.device.signalSemaphore(sig) == vk::Result::eSuccess,
					        "could not signal timeline gate semaphore");
					Require(WaitUntil([&] {
						        master.Refresh();
						        return master.IsFree(gated_tick);
					        }, 2000),
					        "gated tick did not finish after signaling");
					Pm4Execution exec;
					Require(cp.Process(exec, cmd_work) == Pm4ProcessResult::Complete, "post-gate dispatch failed");
					if (scheduler.CurrentTick() != tick_busy + 1) {
						failure = "queued work did not flush after previous GPU submission became free";
					}
				}
			}

			if (failure == nullptr) {
				bool checked_window = false;
				for (uint32_t attempt = 0; attempt < 3u && !checked_window && failure == nullptr; attempt++) {
					scheduler.Finish();
					std::this_thread::sleep_for(std::chrono::milliseconds(2));
					const auto tick_a = scheduler.CurrentTick();
					for (uint32_t i = 0; i < 8u; i++) {
						Pm4Execution exec;
						Require(cp.Process(exec, cmd_work) == Pm4ProcessResult::Complete, "pacing setup dispatch failed");
					}
					if (scheduler.CurrentTick() != tick_a + 1) {
						failure = "pacing setup batch did not flush";
						break;
					}
					const int64_t t_flush = Common::SteadyNs();
					Require(WaitUntil([&] { return scheduler.SubmittedTick() >= tick_a; }, 2000),
					        "pacing setup tick was not submitted");
					if (Common::SteadyNs() - t_flush < 400'000) {
						const auto tick_b = scheduler.CurrentTick();
						for (uint32_t i = 0; i < 8u; i++) {
							Pm4Execution exec;
							Require(cp.Process(exec, cmd_work) == Pm4ProcessResult::Complete,
							        "pacing window dispatch failed");
						}
						if (Common::SteadyNs() - t_flush < 450'000) {
							checked_window = true;
							if (scheduler.CurrentTick() != tick_b) {
								failure = "idle flush fired inside MinFlushGapNs pacing window";
								break;
							}
							std::this_thread::sleep_for(std::chrono::milliseconds(2));
							Require(WaitUntil([&] {
								        master.Refresh();
								        return master.IsFree(tick_a);
							        }, 2000),
							        "pacing setup tick did not finish");
							Pm4Execution exec;
							Require(cp.Process(exec, cmd_work) == Pm4ProcessResult::Complete,
							        "post-pacing dispatch failed");
							if (scheduler.CurrentTick() != tick_b + 1) {
								failure = "work did not flush after MinFlushGapNs pacing window elapsed";
							}
						}
					}
				}
			}
		});
	}
	return failure;
}

int RunAllProbes() {
	try {
		Common::InitializeThreads();
		Config::Initialize();
		Config::Load(Config::ConfigOptions {});
		KytyShimTests::TestVulkanDevice gpu;
		if (const auto* unavailable = gpu.Initialize(false, true)) {
			const bool required = std::getenv("ANYPS5_REQUIRE_VULKAN") != nullptr;
			std::fprintf(stderr, "kyty_shim_paced_idle_submit: %s, no usable Vulkan device (%s)\n",
			             required ? "FAILED" : "skipped", unavailable);
			return required ? 1 : 77;
		}
		Require(gpu.graphics.CreateAllocator(), "could not create the Vulkan allocator");
		if (const auto* failure = ProbeIdleFlushDispatchesWithoutExplicitFlush(gpu.graphics)) {
			std::fprintf(stderr, "kyty_shim_paced_idle_submit: FAILED: %s\n", failure);
			return 1;
		}
		if (const auto* failure = ProbePacingAndNoWorkSuppression(gpu.graphics)) {
			std::fprintf(stderr, "kyty_shim_paced_idle_submit: FAILED: %s\n", failure);
			return 1;
		}
		std::printf("kyty_shim_paced_idle_submit: ok\n");
		return 0;
	} catch (const std::exception& error) {
		std::fprintf(stderr, "kyty_shim_paced_idle_submit: FAILED: %s\n", error.what());
		return 1;
	}
}

}

extern "C" int RunKytyPacedIdleSubmitTest() {
	return RunAllProbes();
}
