#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>

#ifdef _WIN32
	#ifdef _WIN64
		#define ZENITH_PLATFORM_WINDOWS
	#else
		#error "x86 Builds are not supported!"
	#endif
#elif defined(__APPLE__) || defined(__MACH__)
	#include <TargetConditionals.h>
	#if TARGET_OS_MAC == 1
		#define ZENITH_PLATFORM_MACOS
	#else
		#error "MacOS only!"
	#endif
#elif defined(__linux__)
	#define ZENITH_PLATFORM_LINUX
#else
	#error "Unknown platform!"
#endif

#ifdef ZENITH_PLATFORM_WINDOWS
	#define ZN_DEBUGBREAK() __debugbreak()
#elif defined(ZENITH_PLATFORM_LINUX) || defined(ZENITH_PLATFORM_MACOS)
	#include <signal.h>
	#define ZN_DEBUGBREAK() raise(SIGTRAP)
#else
	#define ZN_DEBUGBREAK()
#endif

#ifdef ZENITH_DEBUG
	#ifdef ZN_ENABLE_ASSERT
		#define ZN_ENABLE_ASSERTS
	#endif
#endif

#if defined(__clang__) && __has_cpp_attribute(clang::musttail)
	#define ZN_HAS_MUSTTAIL 1
	#define ZN_MUSTTAIL [[clang::musttail]]
#elif defined(__GNUC__) && (__GNUC__ >= 15) && __has_cpp_attribute(clang::musttail)
	#define ZN_HAS_MUSTTAIL 1
	#define ZN_MUSTTAIL [[clang::musttail]]
#else
	#define ZN_HAS_MUSTTAIL 0
	#define ZN_MUSTTAIL
#endif

#if (defined(__clang__) || defined(__GNUC__)) && __has_cpp_attribute(gnu::noinline)
	#define ZN_HAS_NOINLINE 1
	#define ZN_NOINLINE [[gnu::noinline]]
#elif defined(_MSC_VER)
	#define ZN_HAS_NOINLINE 1
	#define ZN_NOINLINE __declspec(noinline)
#else
	#define ZN_HAS_NOINLINE 0
	#define ZN_NOINLINE
#endif

#if (defined(__clang__) || defined(__GNUC__)) && __has_cpp_attribute(gnu::cold)
	#define ZN_HAS_COLD 1
	#define ZN_COLD [[gnu::cold]]
#else
	#define ZN_HAS_COLD 0
	#define ZN_COLD
#endif

#if defined(__clang__)
	#define ZN_HAS_NOVEC 1
	#define ZN_NOVEC _Pragma("clang loop vectorize(disable)")
#elif defined(__GNUC__) && (__GNUC__ >= 14)
	#define ZN_HAS_NOVEC 1
	#define ZN_NOVEC _Pragma("GCC novector")
#elif defined(_MSC_VER)
	#define ZN_HAS_NOVEC 1
	#define ZN_NOVEC __pragma(loop(no_vector))
#else
	#define ZN_HAS_NOVEC 0
	#define ZN_NOVEC
#endif

namespace Zenith {

	#if ZN_HAS_MUSTTAIL
		using StepRet = void;
	#else
		struct Instruction;
		using StepRet = const Instruction*;
	#endif
	

	constexpr size_t DEFAULT_STACK_SIZE = 4096;
	constexpr size_t MAX_STACK_SIZE = 65536;
	constexpr size_t MAX_CALL_FRAMES = 256;
	constexpr uint16_t MAX_Bx = std::numeric_limits<uint16_t>::max();
	constexpr uint16_t INVALID_PROTO = std::numeric_limits<uint16_t>::max();
	constexpr uint8_t INVALID_REG = 255;
	constexpr uint32_t EMPTY_BUCKET = UINT32_MAX;
	constexpr size_t INITIAL_BUCKETS = 64;
	constexpr size_t LOAD_FACTOR_NUM = 7;
	constexpr size_t LOAD_FACTOR_DEN = 10;

	template<auto...>
    inline constexpr bool always_false_v = false;

	struct DepthGuard
	{
		uint32_t& depth;
		explicit DepthGuard(uint32_t& d) : depth(d) { ++depth; }
		~DepthGuard() { --depth; }
	};

	template<typename T>
	using Scope = std::unique_ptr<T>;
	template<typename T, typename ... Args>
	constexpr Scope<T> CreateScope(Args&& ... args)
	{
		return std::make_unique<T>(std::forward<Args>(args)...);
	}

	template<typename T>
	using Ref = std::shared_ptr<T>;
	template<typename T, typename ... Args>
	constexpr Ref<T> CreateRef(Args&& ... args)
	{
		return std::make_shared<T>(std::forward<Args>(args)...);
	}
}
