// Copyright (c) 2013-2014 Sandstorm Development Group, Inc. and contributors
// Licensed under the MIT License:
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in
// all copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
// THE SOFTWARE.

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#if _WIN32 || __CYGWIN__
#include "win32-api-version.h"
#endif

#if (_WIN32 && _M_X64) || (__CYGWIN__ && __x86_64__)
// Currently the Win32 stack-trace code only supports x86_64. We could easily extend it to support
// i386 as well but it requires some code changes around how we read the context to start the
// trace.
#define KJ_USE_WIN32_DBGHELP 1
#endif

#include "exception.h"
#include "string.h"
#include "debug.h"
#include "miniposix.h"
#include "function.h"
#include "main.h"
#include <stdlib.h>
#include <string.h>
#include <exception>
#include <new>
#include <signal.h>
#include <stdint.h>
#ifndef _WIN32
#include <fcntl.h>
#include <sys/mman.h>
#endif
#include "io.h"

#if !KJ_NO_RTTI
#include <typeinfo>
#endif
#if __GNUC__
#include <cxxabi.h>
#endif

#if (__linux__ && __GLIBC__ && !__UCLIBC__) || __APPLE__
#define KJ_HAS_BACKTRACE 1
#include <execinfo.h>
#endif

#if __linux__ && KJ_HAS_BACKTRACE && \
    (KJ_HAS_COMPILER_FEATURE(address_sanitizer) || defined(__SANITIZE_ADDRESS__) || \
     KJ_HAS_COMPILER_FEATURE(thread_sanitizer) || defined(__SANITIZE_THREAD__))
// ASan and TSan intercept backtrace().
#define KJ_BACKTRACE_INTERCEPTED 1
#else
#define KJ_BACKTRACE_INTERCEPTED 0
#endif

#ifndef KJ_BACKTRACE_WITH_UNWINDER
// The sanitizers' backtrace() interceptor takes a scratch buffer from the sanitizer's internal
// allocator, under a spin lock that a thread cannot take twice. A signal handler that traces a
// thread interrupted while it held that lock, as it briefly does in every backtrace() call, would
// spin forever. So under ASan we call the unwinder directly, as glibc's backtrace() does,
// bypassing the interceptor.
//
// TSan delivers crash signals such as SIGSEGV at once too, but doing so under TSan isn't safe in
// the first place: the handler's instrumented code takes a TSan lock that the interrupted thread
// may hold, so it can deadlock before it gets here. Define this to 1 to bypass the interceptor
// anyway, or to 0 to keep it under ASan.
#if __linux__ && KJ_HAS_BACKTRACE && \
    (KJ_HAS_COMPILER_FEATURE(address_sanitizer) || defined(__SANITIZE_ADDRESS__))
#define KJ_BACKTRACE_WITH_UNWINDER 1
#else
#define KJ_BACKTRACE_WITH_UNWINDER 0
#endif
#endif

#if KJ_BACKTRACE_WITH_UNWINDER
#include <unwind.h>
#endif

#if _WIN32 || __CYGWIN__
#include <windows.h>
#include "windows-sanity.h"
#include <dbghelp.h>
#endif

#if (__linux__ || __APPLE__ || __CYGWIN__)
#include <stdio.h>
#include <pthread.h>
#endif

#if __CYGWIN__
#include <sys/cygwin.h>
#include <ucontext.h>
#endif

#if KJ_HAS_LIBDL
#include "dlfcn.h"
#include <sys/wait.h>
#endif

#if _MSC_VER
#include <intrin.h>  // _ReturnAddress
#endif

#if KJ_HAS_COMPILER_FEATURE(address_sanitizer) || defined(__SANITIZE_ADDRESS__)
#include <sanitizer/lsan_interface.h>
#else
static void __lsan_ignore_object(const void* p) {}
#endif
// TODO(cleanup): Remove the LSAN stuff per https://github.com/capnproto/capnproto/pull/1255
// feedback.

namespace {
template <typename T>
inline T* lsanIgnoreObjectAndReturn(T* ptr) {
  // Defensively lsan_ignore_object since the documentation doesn't explicitly specify what happens
  // if you call this multiple times on the same object.
  // TODO(cleanup): Remove this per https://github.com/capnproto/capnproto/pull/1255.
  __lsan_ignore_object(ptr);
  return ptr;
}
}

namespace kj {

StringPtr KJ_STRINGIFY(LogSeverity severity) {
  static const char* SEVERITY_STRINGS[] = {
    "info",
    "warning",
    "error",
    "fatal",
    "debug"
  };

  return SEVERITY_STRINGS[static_cast<uint>(severity)];
}

#if KJ_USE_WIN32_DBGHELP

namespace {

struct Dbghelp {
  // Load dbghelp.dll dynamically since we don't really need it, it's just for debugging.

  HINSTANCE lib;

  BOOL (WINAPI *symInitialize)(HANDLE hProcess,PCSTR UserSearchPath,BOOL fInvadeProcess);
  BOOL (WINAPI *stackWalk64)(
      DWORD MachineType,HANDLE hProcess,HANDLE hThread,
      LPSTACKFRAME64 StackFrame,PVOID ContextRecord,
      PREAD_PROCESS_MEMORY_ROUTINE64 ReadMemoryRoutine,
      PFUNCTION_TABLE_ACCESS_ROUTINE64 FunctionTableAccessRoutine,
      PGET_MODULE_BASE_ROUTINE64 GetModuleBaseRoutine,
      PTRANSLATE_ADDRESS_ROUTINE64 TranslateAddress);
  PVOID (WINAPI *symFunctionTableAccess64)(HANDLE hProcess,DWORD64 AddrBase);
  DWORD64 (WINAPI *symGetModuleBase64)(HANDLE hProcess,DWORD64 qwAddr);
  BOOL (WINAPI *symGetLineFromAddr64)(
      HANDLE hProcess,DWORD64 qwAddr,PDWORD pdwDisplacement,PIMAGEHLP_LINE64 Line64);

#if __GNUC__ && !__clang__ && __GNUC__ >= 8
// GCC 8 warns that our reinterpret_casts of function pointers below are casting between
// incompatible types. Yes, GCC, we know that. This is the nature of GetProcAddress(); it returns
// everything as `long long int (*)()` and we have to cast to the actual type.
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wcast-function-type"
#endif
  Dbghelp()
      : lib(LoadLibraryA("dbghelp.dll")),
        symInitialize(lib == nullptr ? nullptr :
            reinterpret_cast<decltype(symInitialize)>(
                GetProcAddress(lib, "SymInitialize"))),
        stackWalk64(symInitialize == nullptr ? nullptr :
            reinterpret_cast<decltype(stackWalk64)>(
                GetProcAddress(lib, "StackWalk64"))),
        symFunctionTableAccess64(symInitialize == nullptr ? nullptr :
            reinterpret_cast<decltype(symFunctionTableAccess64)>(
                GetProcAddress(lib, "SymFunctionTableAccess64"))),
        symGetModuleBase64(symInitialize == nullptr ? nullptr :
            reinterpret_cast<decltype(symGetModuleBase64)>(
                GetProcAddress(lib, "SymGetModuleBase64"))),
        symGetLineFromAddr64(symInitialize == nullptr ? nullptr :
            reinterpret_cast<decltype(symGetLineFromAddr64)>(
                GetProcAddress(lib, "SymGetLineFromAddr64"))) {
    if (symInitialize != nullptr) {
      symInitialize(GetCurrentProcess(), NULL, TRUE);
    }
  }
#if __GNUC__ && !__clang__ && __GNUC__ >= 9
#pragma GCC diagnostic pop
#endif
};

const Dbghelp& getDbghelp() {
  static Dbghelp dbghelp;
  return dbghelp;
}

ArrayPtr<void* const> getStackTrace(ArrayPtr<void*> space, HANDLE thread, CONTEXT& context) {
  // NOTE: Apparently there is a function CaptureStackBackTrace() that is equivalent to glibc's
  //   backtrace(). Somehow I missed that when I originally wrote this. However,
  //   CaptureStackBackTrace() does not accept a CONTEXT parameter; it can only trace the caller.
  //   That's more problematic on Windows where breakHandler(), sehHandler(), and Cygwin signal
  //   handlers all depend on the ability to pass a CONTEXT. So we'll keep this code, which works
  //   after all.

  const Dbghelp& dbghelp = getDbghelp();
  if (dbghelp.stackWalk64 == nullptr ||
      dbghelp.symFunctionTableAccess64 == nullptr ||
      dbghelp.symGetModuleBase64 == nullptr) {
    return nullptr;
  }

  STACKFRAME64 frame = {};

  frame.AddrPC.Offset = context.Rip;
  frame.AddrPC.Mode = AddrModeFlat;
  frame.AddrStack.Offset = context.Rsp;
  frame.AddrStack.Mode = AddrModeFlat;
  frame.AddrFrame.Offset = context.Rbp;
  frame.AddrFrame.Mode = AddrModeFlat;

  HANDLE process = GetCurrentProcess();

  uint count = 0;
  for (; count < space.size(); count++) {
    if (!dbghelp.stackWalk64(IMAGE_FILE_MACHINE_AMD64, process, thread,
          &frame, &context, NULL, dbghelp.symFunctionTableAccess64,
          dbghelp.symGetModuleBase64, NULL)){
      break;
    }

    // Subtract 1 from each address so that we identify the calling instructions, rather than the
    // return addresses (which are typically the instruction after the call).
    space[count] = reinterpret_cast<void*>(frame.AddrPC.Offset - 1);
  }

  return space.first(count);
}

}  // namespace
#endif

#if KJ_HAS_LIBDL

namespace {

struct PipePair {
  kj::OwnFd readEnd;
  kj::OwnFd writeEnd;
};

PipePair raiiPipe() {
  // The pipes are close-on-exec so that a subprocess started concurrently by another thread does
  // not inherit them. If it did, it would hold the write end of this subprocess's stdin open, so
  // this subprocess would never see EOF. Two threads symbolizing at once could then each wait
  // forever for a subprocess that is waiting on the other thread's.
  int fds[2]{};
#if __linux__ && !__BIONIC__
  KJ_SYSCALL(pipe2(fds, O_CLOEXEC));
  return PipePair { OwnFd(fds[0]), OwnFd(fds[1]) };
#else
  // A subprocess that another thread forks between pipe() and fcntl() still inherits the pipe,
  // and this subprocess won't see EOF until that one exits. If the other thread is symbolizing
  // too, it made its own pipes close-on-exec before forking, so this thread's subprocess doesn't
  // inherit them in turn, and the two threads can't deadlock.
  KJ_SYSCALL(pipe(fds));
  PipePair result { OwnFd(fds[0]), OwnFd(fds[1]) };
  KJ_SYSCALL(fcntl(result.readEnd, F_SETFD, FD_CLOEXEC));
  KJ_SYSCALL(fcntl(result.writeEnd, F_SETFD, FD_CLOEXEC));
  return result;
#endif
}

// A simple subprocess wrapper with in/out pipes.
struct Subprocess {
  // Execute command with a shell.
  static kj::Maybe<Subprocess> exec(const char* argv[]) noexcept {
    // Since this is used during error handling we do not to try to free resources in
    // case of errors.

    auto in = raiiPipe();
    auto out = raiiPipe();

    pid_t pid;
    KJ_SYSCALL(pid = fork());
    if (pid > 0) {
      // parent
      return Subprocess({ .pid = pid, .in = kj::mv(in.writeEnd), .out = kj::mv(out.readEnd) });
    } else {
      // child
      in.writeEnd = nullptr;
      out.readEnd = nullptr;

      // redirect stdin & stdout
      KJ_SYSCALL(dup2(in.readEnd, 0));
      KJ_SYSCALL(dup2(out.writeEnd, 1));
      // If a pipe end already had the target number, dup2() leaves it as is, i.e. close-on-exec.
      KJ_SYSCALL(fcntl(0, F_SETFD, 0));
      KJ_SYSCALL(fcntl(1, F_SETFD, 0));

      KJ_SYSCALL_HANDLE_ERRORS(execvp(argv[0], const_cast<char**>(argv))) {
        case ENOENT:
          _exit(2);
        default:
          KJ_FAIL_SYSCALL("execvp", error);
      }
      KJ_UNREACHABLE;
    }
  }

  int wait() {
    int status;
    KJ_SYSCALL(waitpid(pid, &status, 0));
    return status;
  }

  pid_t pid;
  kj::OwnFd in;
  kj::OwnFd out;
};

String stringifyStackTraceWithLlvm(ArrayPtr<void* const> trace) {
  const char* llvmSymbolizer = getenv("LLVM_SYMBOLIZER");
  if (llvmSymbolizer == nullptr) {
    llvmSymbolizer = "llvm-symbolizer";
  }

  const char* argv[] = {
    llvmSymbolizer,
    "--relativenames",
    nullptr
  };

  bool disableSigpipeOnce KJ_UNUSED = []() {
    // Just in case for some reason SIGPIPE is not already disabled in this process, disable it
    // now, otherwise the below will fail in the case that llvm-symbolizer is not found. Note
    // that if the process creates a kj::UnixEventPort, then SIGPIPE will already be disabled.
    signal(SIGPIPE, SIG_IGN);
    return false;
  }();

  try {
    KJ_IF_SOME(subprocess, Subprocess::exec(argv)) {
      // write addresses as "CODE <file_name> <hex_address>" lines.
      auto addrs = strArray(KJ_MAP(addr, trace) {
        Dl_info info;
        if (dladdr(addr, &info)) {
          uintptr_t offset = reinterpret_cast<uintptr_t>(addr) -
                              reinterpret_cast<uintptr_t>(info.dli_fbase);
          return kj::str("CODE ", info.dli_fname, " 0x", reinterpret_cast<void*>(offset));
        } else {
          return kj::str("CODE 0x", reinterpret_cast<void*>(addr));
        }
      }, "\n");
      if (write(subprocess.in, addrs.cStr(), addrs.size()) != addrs.size()) {
        // Ignore EPIPE, which means the process exited early. We'll deal with it below, presumably.
        if (errno != EPIPE) {
          KJ_LOG(ERROR, "write error", strerror(errno));
          return nullptr;
        }
      }
      subprocess.in = nullptr;

      // read result
      // Note that fdopen() takes ownership of the FD and will close it later.
      auto out = fdopen(subprocess.out.release(), "r");
      if (!out) {
        KJ_LOG(ERROR, "fdopen error", strerror(errno));
        return nullptr;
      }
      KJ_DEFER(fclose(out));

      kj::String lines[256];
      size_t i = 0;
      for (char line[512]{}; fgets(line, sizeof(line), out) != nullptr;) {
        if (i < kj::size(lines)) {
          lines[i++] = kj::str(line);
        }
      }
      int status = subprocess.wait();
      if (WIFEXITED(status)) {
        if (WEXITSTATUS(status) != 0) {
          if (WEXITSTATUS(status) == 2) {
            static bool logged = false;
            if (!logged) {
              KJ_LOG(WARNING, kj::str(llvmSymbolizer, " was not found. "
                  "To symbolize stack traces, install it in your $PATH or set $LLVM_SYMBOLIZER to "
                  "the location of the binary. When running tests under bazel, use "
                  "`--test_env=LLVM_SYMBOLIZER=<path>`."));
              logged = true;
            }
          } else {
            KJ_LOG(ERROR, "bad exit code", WEXITSTATUS(status));
          }
          return nullptr;
        }
      } else {
        KJ_LOG(ERROR, "bad exit status", status);
        return nullptr;
      }
      return kj::str("\n", kj::strArray(kj::arrayPtr(lines, i), ""));
    } else {
      return kj::str("\nerror starting llvm-symbolizer");
    }
  } catch (...) {
    auto exception = getCaughtExceptionAsKj();

    // Carefully log only the exception description here, since we don't want to trigger stack
    // trace stringification recursively!
    KJ_LOG(ERROR, "caught exception while trying to stringify stack trace",
        exception.getDescription());
    return nullptr;
  }
}

} // namespace

#endif

#if KJ_BACKTRACE_WITH_UNWINDER
namespace {

struct UnwinderTrace {
  ArrayPtr<void*> space;
  size_t size = 0;
  bool skippedOwnFrame = false;
  _Unwind_Word lastCfa = 0;
};

_Unwind_Reason_Code addUnwinderFrame(_Unwind_Context* context, void* arg) {
  auto& trace = *static_cast<UnwinderTrace*>(arg);
  if (!trace.skippedOwnFrame) {
    // The first frame is unwinderBacktrace() itself, which backtrace() wouldn't report either.
    trace.skippedOwnFrame = true;
    return _URC_NO_REASON;
  }

  auto ip = reinterpret_cast<void*>(_Unwind_GetIP(context));
  auto cfa = _Unwind_GetCFA(context);
  if (trace.size > 0 && trace.space[trace.size - 1] == ip && trace.lastCfa == cfa) {
    // Like backtrace(), stop if the unwinder isn't making progress.
    return _URC_END_OF_STACK;
  }
  trace.space[trace.size++] = ip;
  trace.lastCfa = cfa;
  return trace.size == trace.space.size() ? _URC_END_OF_STACK : _URC_NO_REASON;
}

KJ_NOINLINE size_t unwinderBacktrace(ArrayPtr<void*> space) {
  // Equivalent to backtrace(space.begin(), space.size()), without the ASan interceptor.
  UnwinderTrace trace{.space = space};
  _Unwind_Backtrace(&addUnwinderFrame, &trace);
  if (trace.size > 1 && trace.space[trace.size - 1] == nullptr) {
    // Like backtrace(), drop the null address the unwinder reports above _start.
    --trace.size;
  }
  return trace.size;
}

}  // namespace
#endif

bool isStackTraceSupported() {
#if KJ_USE_WIN32_DBGHELP || KJ_HAS_BACKTRACE
  return true;
#else
  return false;
#endif
}

KJ_NOINLINE ArrayPtr<void* const> getStackTrace(ArrayPtr<void*> space) {
  // Low-level non-allocating getStackTrace functionality

  if (space.size() == 0) {
    return nullptr;
  }

  if (getExceptionCallback().stackTraceMode() == ExceptionCallback::StackTraceMode::NONE) {
    return nullptr;
  }

#if KJ_USE_WIN32_DBGHELP
  CONTEXT context;
  RtlCaptureContext(&context);
  return getStackTrace(space, GetCurrentThread(), context);
#elif KJ_HAS_BACKTRACE
#if KJ_BACKTRACE_WITH_UNWINDER
  size_t size = unwinderBacktrace(space);
#else
  size_t size = backtrace(space.begin(), space.size());
#endif
  for (auto& addr: space.first(size)) {
    // The addresses produced by backtrace() are return addresses, which means they point to the
    // instruction immediately after the call. Invoking addr2line on these can be confusing because
    // it often points to the next line. If the next instruction is inlined from another function,
    // the trace can be extra-confusing, since now it claims to be in a function that was not
    // actually on the call stack. If we subtract 1 from each address, though, we get a much more
    // reasonable trace. This may cause the addresses to be invalid instruction pointers if the
    // instructions were multi-byte, but it appears addr2line is able to cope with this.
    addr = reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(addr) - 1);
  }
  return space.first(size);
#else
  return nullptr;
#endif
}

namespace {

size_t saturatingAdd(size_t a, size_t b) {
  const size_t max = kj::maxValue;
  return (a > max - b) ? max : (a + b);
}

ArrayPtr<void* const> trimStackTrace(ArrayPtr<void* const> trace, size_t ignoreCount) {
#if KJ_BACKTRACE_INTERCEPTED && !KJ_BACKTRACE_WITH_UNWINDER
  // The sanitizer's backtrace() interceptor adds a frame.
  constexpr size_t interceptorFrames = 1;
#else
  constexpr size_t interceptorFrames = 0;
#endif

  return trace.slice(kj::min(saturatingAdd(ignoreCount, interceptorFrames), trace.size()));
}

}  // namespace

KJ_NOINLINE ArrayPtr<void* const> getStackTrace(ArrayPtr<void*> space, size_t ignoreCount) {
  ignoreCount = saturatingAdd(ignoreCount, 2 /* this frame + getStackTrace(space) frame */);
  return trimStackTrace(getStackTrace(space), ignoreCount);
}

Vector<void*> getStackTrace(size_t ignoreCount) {
  static_assert(KJ_STACK_TRACE_MAX_SIZE > 0);
  constexpr size_t maxSize = KJ_STACK_TRACE_MAX_SIZE;
  ignoreCount = saturatingAdd(ignoreCount, 2 /* this frame + getStackTrace(space) frame */);

  // Try a buffer on the stack first.
  void* space[32]{};
  auto stackSpace = arrayPtr(space).first(kj::min(kj::size(space), maxSize));
  auto trace = getStackTrace(stackSpace);
  if (trace.size() < stackSpace.size() || stackSpace.size() == maxSize) {
    trace = trimStackTrace(trace, ignoreCount);
    kj::Vector<void*> result(trace.size());
    result.addAll(trace);
    return result;
  }

  // The stack buffer wasn't enough; switch to a heap-allocated Vector.
  kj::Vector<void*> vec(kj::min(size_t(64), maxSize));
  for (;;) {
    vec.resize(vec.capacity());

    auto trace = getStackTrace(vec);
    if (trace.size() < vec.size() || vec.capacity() >= maxSize) {
      trace = trimStackTrace(trace, ignoreCount);
      if (trace.size() > 0) {
        memmove(vec.begin(), trace.begin(), trace.asBytes().size());
      }
      vec.truncate(trace.size());
      return kj::mv(vec);
    }
    vec.reserve(kj::min(vec.capacity() * 2, maxSize));
  }
}

#if (__GNUC__ && !_WIN32) || __clang__
// Allow dependents to override the implementation of stack symbolication by making it a weak
// symbol. We prefer weak symbols over some sort of callback registration mechanism because this
// allows an alternate symbolication library to be easily linked into tests without changing the
// code of the test.
__attribute__((weak))
#endif
String stringifyStackTrace(ArrayPtr<void* const> trace) {
  if (trace.size() == 0) return nullptr;
  if (getExceptionCallback().stackTraceMode() != ExceptionCallback::StackTraceMode::FULL) {
    return nullptr;
  }

#if KJ_HAS_LIBDL
  return stringifyStackTraceWithLlvm(trace);

#elif KJ_USE_WIN32_DBGHELP && _MSC_VER

  // Try to get file/line using SymGetLineFromAddr64(). We don't bother if we aren't on MSVC since
  // this requires MSVC debug info.
  //
  // TODO(someday): We could perhaps shell out to addr2line on MinGW.

  const Dbghelp& dbghelp = getDbghelp();
  if (dbghelp.symGetLineFromAddr64 == nullptr) return nullptr;

  HANDLE process = GetCurrentProcess();

  KJ_STACK_ARRAY(String, lines, trace.size(), 32, 32);

  for (auto i: kj::indices(trace)) {
    IMAGEHLP_LINE64 lineInfo = {};
    lineInfo.SizeOfStruct = sizeof(lineInfo);
    DWORD displacement;
    if (dbghelp.symGetLineFromAddr64(process, reinterpret_cast<DWORD64>(trace[i]), &displacement, &lineInfo)) {
      lines[i] = kj::str('\n', lineInfo.FileName, ':', lineInfo.LineNumber);
    }
  }

  return strArray(lines, "");

#elif (__linux__ || __APPLE__ || __CYGWIN__) && !__ANDROID__
  // We want to generate a human-readable stack trace.

  // TODO(someday):  It would be really great if we could avoid farming out to another process
  //   and do this all in-process, but that may involve onerous requirements like large library
  //   dependencies or using -rdynamic.

  // The environment manipulation is not thread-safe, so lock a mutex.  This could still be
  // problematic if another thread is manipulating the environment in unrelated code, but there's
  // not much we can do about that.  This is debug-only anyway and only an issue when LD_PRELOAD
  // is in use.
  static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
  pthread_mutex_lock(&mutex);
  KJ_DEFER(pthread_mutex_unlock(&mutex));

  // Don't heapcheck / intercept syscalls.
  const char* preload = getenv("LD_PRELOAD");
  String oldPreload;
  if (preload != nullptr) {
    oldPreload = heapString(preload);
    unsetenv("LD_PRELOAD");
  }
  KJ_DEFER(if (oldPreload != nullptr) { setenv("LD_PRELOAD", oldPreload.cStr(), true); });

  String lines[32];
  FILE* p = nullptr;
  auto strTrace = strArray(trace, " ");

#if __linux__
  if (access("/proc/self/exe", R_OK) < 0) {
    // Apparently /proc is not available?
    return nullptr;
  }

  // Obtain symbolic stack trace using addr2line.
  // TODO(cleanup): Use fork() and exec() or maybe our own Subprocess API (once it exists), to
  //   avoid depending on a shell.
  p = popen(str("addr2line -e /proc/", getpid(), "/exe ", strTrace).cStr(), "r");
#elif __APPLE__
  // The Mac OS X equivalent of addr2line is atos.
  // (Internally, it uses the private CoreSymbolication.framework library.)
  p = popen(str("xcrun atos -p ", getpid(), ' ', strTrace).cStr(), "r");
#elif __CYGWIN__
  wchar_t exeWinPath[MAX_PATH];
  if (GetModuleFileNameW(nullptr, exeWinPath, sizeof(exeWinPath)) == 0) {
    return nullptr;
  }
  char exePosixPath[MAX_PATH * 2];
  if (cygwin_conv_path(CCP_WIN_W_TO_POSIX, exeWinPath, exePosixPath, sizeof(exePosixPath)) < 0) {
    return nullptr;
  }
  p = popen(str("addr2line -e '", exePosixPath, "' ", strTrace).cStr(), "r");
#endif

  if (p == nullptr) {
    return nullptr;
  }

  char line[512]{};
  size_t i = 0;
  while (i < kj::size(lines) && fgets(line, sizeof(line), p) != nullptr) {
    // Don't include exception-handling infrastructure or promise infrastructure in stack trace.
    // addr2line output matches file names; atos output matches symbol names.
    if (strstr(line, "kj/common.c++") != nullptr ||
        strstr(line, "kj/exception.") != nullptr ||
        strstr(line, "kj/debug.") != nullptr ||
        strstr(line, "kj/async.") != nullptr ||
        strstr(line, "kj/async-prelude.h") != nullptr ||
        strstr(line, "kj/async-inl.h") != nullptr ||
        strstr(line, "kj::Exception") != nullptr ||
        strstr(line, "kj::_::Debug") != nullptr) {
      continue;
    }

    size_t len = strlen(line);
    if (len > 0 && line[len-1] == '\n') line[len-1] = '\0';
    lines[i++] = str("\n    ", trimSourceFilename(line), ": returning here");
  }

  // Skip remaining input.
  while (fgets(line, sizeof(line), p) != nullptr) {}

  pclose(p);

  return strArray(arrayPtr(lines, i), "");

#else
  return nullptr;
#endif
}

String stringifyStackTraceAddresses(ArrayPtr<void* const> trace) {
#if KJ_HAS_LIBDL
  return strArray(KJ_MAP(addr, trace) {
    Dl_info info;
    // Shared libraries are mapped near the end of the address space while the executable is mapped
    // near the beginning. We want to print addresses in the executable as raw addresses, not
    // offsets, since that's what addr2line expects for executables. For shared libraries it
    // expects offsets. In any case, most frames are likely to be in the main executable so it
    // makes the output cleaner if we don't repeatedly write its name.
    if (reinterpret_cast<uintptr_t>(addr) >= 0x400000000000ull && dladdr(addr, &info)) {
      uintptr_t offset = reinterpret_cast<uintptr_t>(addr) -
                         reinterpret_cast<uintptr_t>(info.dli_fbase);
      return kj::str(info.dli_fname, '@', reinterpret_cast<void*>(offset));
    } else {
      return kj::str(addr);
    }
  }, " ");
#else
  // TODO(someday): Support other platforms.
  return kj::strArray(trace, " ");
#endif
}

StringPtr stringifyStackTraceAddresses(ArrayPtr<void* const> trace, ArrayPtr<char> scratch) {
  // Version which writes into a pre-allocated buffer. This is safe for signal handlers to the
  // extent that dladdr() is safe.
  //
  // TODO(cleanup): We should improve the KJ stringification framework so that there's a way to
  //   write this string directly into a larger message buffer with strPreallocated().

#if KJ_HAS_LIBDL
  char* ptr = scratch.begin();
  char* limit = scratch.end() - 1;

  for (auto addr: trace) {
    Dl_info info;
    // Shared libraries are mapped near the end of the address space while the executable is mapped
    // near the beginning. We want to print addresses in the executable as raw addresses, not
    // offsets, since that's what addr2line expects for executables. For shared libraries it
    // expects offsets. In any case, most frames are likely to be in the main executable so it
    // makes the output cleaner if we don't repeatedly write its name.
    if (reinterpret_cast<uintptr_t>(addr) >= 0x400000000000ull && dladdr(addr, &info)) {
      uintptr_t offset = reinterpret_cast<uintptr_t>(addr) -
                         reinterpret_cast<uintptr_t>(info.dli_fbase);
      ptr = _::fillLimited(ptr, limit, kj::StringPtr(info.dli_fname), "@0x"_kj, hex(offset));
    } else {
      ptr = _::fillLimited(ptr, limit, toCharSequence(addr));
    }

    ptr = _::fillLimited(ptr, limit, " "_kj);
  }
  *ptr = '\0';
  return StringPtr(scratch.begin(), ptr);
#else
  // TODO(someday): Support other platforms.
  return kj::strPreallocated(scratch, kj::delimited(trace, " "));
#endif
}

String getStackTrace() {
  auto trace = getStackTrace(2);
  return kj::str(stringifyStackTraceAddresses(trace), stringifyStackTrace(trace));
}

namespace {

[[noreturn]] void terminateHandler() {
  // ignoreCount = 3 to ignore std::terminate entry.
  auto trace = kj::getStackTrace(3);

  kj::String message;

  auto eptr = std::current_exception();
  if (eptr != nullptr) {
    try {
      std::rethrow_exception(eptr);
    } catch (const kj::Exception& exception) {
      message = kj::str("*** Fatal uncaught kj::Exception: ", exception, '\n');
    } catch (const std::exception& exception) {
      message = kj::str("*** Fatal uncaught std::exception: ", exception.what(),
                        "\nstack: ", stringifyStackTraceAddresses(trace),
                                     stringifyStackTrace(trace), '\n');
    } catch (...) {
      message = kj::str("*** Fatal uncaught exception of type: ", kj::getCaughtExceptionType(),
                        "\nstack: ", stringifyStackTraceAddresses(trace),
                                     stringifyStackTrace(trace), '\n');
    }
  } else {
    // std::current_exception() only reports an exception that is "currently being handled". When
    // terminate() is reached because an exception escaped a noexcept function, some ABIs -- the
    // MSVC one in particular -- have not begun handling it yet, so nothing is reported here even
    // though an exception is very much in flight. KJ tracks its own exceptions independently of
    // the C++ runtime, so fall back to that rather than reporting nothing at all. Unlike a stack
    // trace taken here, a kj::Exception names the throw site and carries its own trace, so this
    // stays useful even when the binary has no symbols.
    InFlightExceptionIterator iter;
    KJ_IF_SOME(exception, iter.next()) {
      message = kj::str("*** Fatal uncaught kj::Exception: ", exception, '\n');
    } else {
      message = kj::str("*** std::terminate() called with no exception"
                        "\nstack: ", stringifyStackTraceAddresses(trace),
                                     stringifyStackTrace(trace), '\n');
    }
  }

  kj::FdOutputStream(STDERR_FILENO).write(message.asBytes());
  _exit(1);
}

}  // namespace

#if KJ_USE_WIN32_DBGHELP && !__CYGWIN__
namespace {

DWORD mainThreadId = 0;

BOOL WINAPI breakHandler(DWORD type) {
  switch (type) {
    case CTRL_C_EVENT:
    case CTRL_BREAK_EVENT: {
      HANDLE thread = OpenThread(THREAD_ALL_ACCESS, FALSE, mainThreadId);
      if (thread != NULL) {
        if (SuspendThread(thread) != (DWORD)-1) {
          CONTEXT context = {};
          context.ContextFlags = CONTEXT_FULL;
          if (GetThreadContext(thread, &context)) {
            void* traceSpace[32];
            auto trace = getStackTrace(traceSpace, thread, context);
            ResumeThread(thread);
            auto message = kj::str("*** Received CTRL+C. stack: ",
                                   stringifyStackTraceAddresses(trace),
                                   stringifyStackTrace(trace), '\n');
            FdOutputStream(STDERR_FILENO).write(message.asBytes());
          } else {
            ResumeThread(thread);
          }
        }
        CloseHandle(thread);
      }
      break;
    }
    default:
      break;
  }

  return FALSE;  // still crash
}

kj::StringPtr exceptionDescription(DWORD code) {
  switch (code) {
    case EXCEPTION_ACCESS_VIOLATION: return "access violation";
    case EXCEPTION_ARRAY_BOUNDS_EXCEEDED: return "array bounds exceeded";
    case EXCEPTION_BREAKPOINT: return "breakpoint";
    case EXCEPTION_DATATYPE_MISALIGNMENT: return "datatype misalignment";
    case EXCEPTION_FLT_DENORMAL_OPERAND: return "denormal floating point operand";
    case EXCEPTION_FLT_DIVIDE_BY_ZERO: return "floating point division by zero";
    case EXCEPTION_FLT_INEXACT_RESULT: return "inexact floating point result";
    case EXCEPTION_FLT_INVALID_OPERATION: return "invalid floating point operation";
    case EXCEPTION_FLT_OVERFLOW: return "floating point overflow";
    case EXCEPTION_FLT_STACK_CHECK: return "floating point stack overflow";
    case EXCEPTION_FLT_UNDERFLOW: return "floating point underflow";
    case EXCEPTION_ILLEGAL_INSTRUCTION: return "illegal instruction";
    case EXCEPTION_IN_PAGE_ERROR: return "page error";
    case EXCEPTION_INT_DIVIDE_BY_ZERO: return "integer divided by zero";
    case EXCEPTION_INT_OVERFLOW: return "integer overflow";
    case EXCEPTION_INVALID_DISPOSITION: return "invalid disposition";
    case EXCEPTION_NONCONTINUABLE_EXCEPTION: return "noncontinuable exception";
    case EXCEPTION_PRIV_INSTRUCTION: return "privileged instruction";
    case EXCEPTION_SINGLE_STEP: return "single step";
    case EXCEPTION_STACK_OVERFLOW: return "stack overflow";
    default: return "(unknown exception code)";
  }
}

LONG WINAPI sehHandler(EXCEPTION_POINTERS* info) {
  void* traceSpace[32];
  auto trace = getStackTrace(traceSpace, GetCurrentThread(), *info->ContextRecord);
  auto message = kj::str("*** Received structured exception #0x",
                         hex(info->ExceptionRecord->ExceptionCode), ": ",
                         exceptionDescription(info->ExceptionRecord->ExceptionCode),
                         "; stack: ",
                         stringifyStackTraceAddresses(trace),
                         stringifyStackTrace(trace), '\n');
  FdOutputStream(STDERR_FILENO).write(message.asBytes());
  return EXCEPTION_EXECUTE_HANDLER;  // still crash
}

}  // namespace

void printStackTraceOnCrash() {
  mainThreadId = GetCurrentThreadId();
  KJ_WIN32(SetConsoleCtrlHandler(breakHandler, TRUE));
  SetUnhandledExceptionFilter(&sehHandler);

  // Also override std::terminate() handler with something nicer for KJ.
  std::set_terminate(&terminateHandler);
}

#elif _WIN32
// Windows, but KJ_USE_WIN32_DBGHELP is not enabled. We can't print useful stack traces, so don't
// try to catch SEH nor ctrl+C.

void printStackTraceOnCrash() {
  std::set_terminate(&terminateHandler);
}

#else
namespace {

StringPtr signalName(int signo) {
#if defined(__GLIBC__)
#if __GLIBC_PREREQ(2, 32)
  const char* desc = sigdescr_np(signo);
  if (desc != nullptr) return desc;
#endif
#endif

#if defined(SIGRTMIN) && defined(SIGRTMAX)
  // sigdescr_np() returns null for real-time signals. The number is already printed separately.
  if (signo >= SIGRTMIN && signo <= SIGRTMAX) return "Real-time signal"_kjc;
#endif

  // Fallback for platforms which don't provide sigdescr_np().
  switch (signo) {
    case SIGSEGV: return "Segmentation fault"_kjc;
    case SIGBUS: return "Bus error"_kjc;
    case SIGFPE: return "Floating-point exception"_kjc;
    case SIGABRT: return "Aborted"_kjc;
    case SIGILL: return "Illegal instruction"_kjc;
    case SIGSYS: return "Bad system call"_kjc;
    default: return "Unknown signal"_kjc;
  }
}

[[noreturn]] void crashHandler(int signo, siginfo_t* info, void* context) {
  void* traceSpace[32]{};

#if KJ_USE_WIN32_DBGHELP
  // Win32 backtracing can't trace its way out of a Cygwin signal handler. However, Cygwin gives
  // us direct access to the CONTEXT, which we can pass to the Win32 tracing functions.
  ucontext_t* ucontext = reinterpret_cast<ucontext_t*>(context);
  // Cygwin's mcontext_t has the same layout as CONTEXT.
  // TODO(someday): Figure out why this produces garbage for SIGINT from ctrl+C. It seems to work
  //   correctly for SIGSEGV.
  CONTEXT win32Context;
  static_assert(sizeof(ucontext->uc_mcontext) >= sizeof(win32Context),
      "mcontext_t should be an extension of CONTEXT");
  memcpy(&win32Context, &ucontext->uc_mcontext, sizeof(win32Context));
  auto trace = getStackTrace(traceSpace, GetCurrentThread(), win32Context);
#elif __linux__ && __x86_64__
  kj::ArrayPtr<void* const> trace;

  // If we're dealing with a segfault, certain kinds of segfaults can confuse glibc's backtrace().
  // Let's try to detect these and make things easier for it.
  ucontext_t* ucontext = reinterpret_cast<ucontext_t*>(context);

  if (signo == SIGSEGV && (void*)ucontext->uc_mcontext.gregs[REG_RIP] == info->si_addr) {
    // The instruction pointer is the address that caused the fault. This implies that we jumped
    // to an invalid address. glibc's backtrace() doesn't know what to do with this. It tries
    // to look up unwind tables for this address, but it doesn't find any, so it gives up -- or
    // worse, it crashes, which leads to no crash report at all.
    //
    // Luckily, it's almost always the case that such a jump was a CALL instruction (not a JMP
    // instruction), as most likely we invoked an invalid function pointer or virtual table
    // entry. A CALL instruction pushes the return address to the stack before jumping. That
    // means that the instruction address we *really* want is easy to find -- the stack pointer
    // is pointing to it!
    //
    // Also fortunate is that glibc's backtrace() uses the same ucontext object that was passed
    // to the signal handler. If we modify it, backtrace() will use the modified version. So
    // let's just fix it up.

    // Copy top of stack into RIP.
    ucontext->uc_mcontext.gregs[REG_RIP] =
        *reinterpret_cast<intptr_t*>(ucontext->uc_mcontext.gregs[REG_RSP]);

    // Pop stack. (Stack grows down.)
    ucontext->uc_mcontext.gregs[REG_RSP] += sizeof(void*);

    // Now trace from here. In order to capture the invalid jump, we prepend the invalid address
    // to the trace.
    kj::ArrayPtr<void*> traceArr(traceSpace);
    trace = kj::getStackTrace(traceArr.slice(1, traceArr.size()), 3);
    trace = kj::arrayPtr(trace.begin() - 1, trace.end());
    const_cast<void*&>(trace[0]) = info->si_addr;
  } else {
    // ignoreCount = 2 to ignore crashHandler() and signal trampoline.
    trace = getStackTrace(traceSpace, 2);
  }
#else
  // ignoreCount = 2 to ignore crashHandler() and signal trampoline.
  auto trace = getStackTrace(traceSpace, 2);
#endif

  char addressBuffer[4096]{};
  auto addresses = stringifyStackTraceAddresses(trace, addressBuffer);

  char messageBuffer[sizeof(addressBuffer)+1024]{};
  auto message = kj::strPreallocated(messageBuffer,
      "*** Received signal #", signo, ": ", signalName(signo),
      "\nstack: ", addresses, '\n');

  // Do not use FdOutputStream here: its error handling can allocate and throw. write() itself is
  // async-signal-safe.
  const char* pos = message.begin();
  size_t remaining = message.size();
  while (remaining > 0) {
    auto n = miniposix::write(STDERR_FILENO, pos, remaining);
    if (n > 0) {
      pos += n;
      remaining -= n;
    } else if (n < 0 && errno == EINTR) {
      continue;
    } else {
      break;
    }
  }
  _exit(1);
}

}  // namespace

void printStackTraceOnCrash() {
  // getStackTrace() lazily initializes the root exception callback, and on glibc the first call to
  // backtrace() dynamically loads libgcc. Both operations allocate memory, so do them before
  // installing the signal handlers.
  void* warmupSpace[1]{};
  getStackTrace(warmupSpace, 0);

  // Set up alternate signal stack so that stack overflows can be handled.
  stack_t stack = {};

#ifndef MAP_ANONYMOUS
#define MAP_ANONYMOUS MAP_ANON
#endif
#ifndef MAP_GROWSDOWN
#define MAP_GROWSDOWN 0
#endif

  stack.ss_size = 65536;
  // Note: ss_sp is char* on FreeBSD, void* on Linux and OSX.
  stack.ss_sp = reinterpret_cast<char*>(mmap(
      nullptr, stack.ss_size, PROT_READ | PROT_WRITE,
      MAP_ANONYMOUS | MAP_PRIVATE | MAP_GROWSDOWN, -1, 0));
  KJ_SYSCALL(sigaltstack(&stack, nullptr));

  // Catch all relevant signals.
  struct sigaction action = {};

  action.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_NODEFER | SA_RESETHAND;
  action.sa_sigaction = &crashHandler;

  // Dump stack on common "crash" signals.
  KJ_SYSCALL(sigaction(SIGSEGV, &action, nullptr));
  KJ_SYSCALL(sigaction(SIGBUS, &action, nullptr));
  KJ_SYSCALL(sigaction(SIGFPE, &action, nullptr));
  KJ_SYSCALL(sigaction(SIGABRT, &action, nullptr));
  KJ_SYSCALL(sigaction(SIGILL, &action, nullptr));

  // Dump stack on unimplemented syscalls -- useful in seccomp sandboxes.
  KJ_SYSCALL(sigaction(SIGSYS, &action, nullptr));

#ifdef KJ_DEBUG
  // Dump stack on keyboard interrupt -- useful for infinite loops. Only in debug mode, though,
  // because stack traces on ctrl+c can be obnoxious for, say, command-line tools.
  KJ_SYSCALL(sigaction(SIGINT, &action, nullptr));
#endif

  // Also override std::terminate() handler with something nicer for KJ.
  std::set_terminate(&terminateHandler);
}
#endif

kj::StringPtr trimSourceFilename(kj::StringPtr filename) {
  // Removes noisy prefixes from source code file name.
  //
  // The goal here is to produce the "canonical" filename given the filename returned by e.g.
  // addr2line. addr2line gives us the full path of the file as passed on the compiler
  // command-line, which in turn is affected by build system and by whether and where we're
  // performing an out-of-tree build.
  //
  // To deal with all this, we look for directory names in the path which we recognize to be
  // locations that represent roots of the source tree. We strip said root and everything before
  // it.
  //
  // On Windows, we often get filenames containing backslashes. Since we aren't allowed to allocate
  // a new string here, we can't do much about this, so our returned "canonical" name will
  // unfortunately end up with backslashes.

  static constexpr kj::StringPtr ROOTS[] = {
    "ekam-provider/canonical/"_kj,  // Ekam source file.
    "ekam-provider/c++header/"_kj,  // Ekam include file.
    "src/"_kj,                      // Non-Ekam source root.
    "tmp/"_kj,                      // Non-Ekam generated code.
#if _WIN32
    "src\\"_kj,                     // Win32 source root.
    "tmp\\"_kj,                     // Win32 generated code.
#endif
  };

  kj::StringPtr result = filename;
  kj::StringPtr rest = filename;
  while (rest.size() > 0) {
    // `rest` starts with a directory name. Check for valid prefixes.
    bool matched = false;
    for (kj::StringPtr root: ROOTS) {
      if (rest.startsWith(root)) {
        // We should keep searching to find the last instance of a root name. Every root ends with
        // a separator, so the rest of the name starts with a directory name too.
        rest = rest.slice(root.size());
        result = rest;
        matched = true;
        break;
      }
    }

    if (!matched) {
      // Skip to the next directory name.
#if _WIN32
      size_t i = 0;
      while (i < rest.size() && rest[i] != '/' && rest[i] != '\\') ++i;
#else
      auto separator = static_cast<const char*>(memchr(rest.begin(), '/', rest.size()));
      size_t i = separator == nullptr ? rest.size() : separator - rest.begin();
#endif
      if (i == rest.size()) break;
      rest = rest.slice(i + 1);
    }
  }

  return result;
}

void resetCrashHandlers() {
#ifndef _WIN32
  struct sigaction action = {};

  action.sa_handler = SIG_DFL;
  KJ_SYSCALL(sigaction(SIGSEGV, &action, nullptr));
  KJ_SYSCALL(sigaction(SIGBUS, &action, nullptr));
  KJ_SYSCALL(sigaction(SIGFPE, &action, nullptr));
  KJ_SYSCALL(sigaction(SIGABRT, &action, nullptr));
  KJ_SYSCALL(sigaction(SIGILL, &action, nullptr));
  KJ_SYSCALL(sigaction(SIGSYS, &action, nullptr));

#ifdef KJ_DEBUG
  KJ_SYSCALL(sigaction(SIGINT, &action, nullptr));
#endif
#endif

  std::set_terminate(nullptr);
}

StringPtr KJ_STRINGIFY(Exception::Type type) {
  static const char* TYPE_STRINGS[] = {
    "failed",
    "overloaded",
    "disconnected",
    "unimplemented"
  };

  uint i = static_cast<uint>(type);
  if (i >= kj::size(TYPE_STRINGS)) {
    i = 0;
  }
  return TYPE_STRINGS[i];
}

// Only log type IDs: detail payloads are opaque and may contain sensitive data.
static String stringifyDetailIds(const Exception& e) {
  auto details = e.getDetails();
  if (details.size() == 0) return nullptr;

  return str("\ndetails: ", strArray(KJ_MAP(detail, details) {
    auto digits = hex(detail.id);
    return str("0x", "0000000000000000"_kj.slice(digits.size()), digits);
  }, " "));
}

String KJ_STRINGIFY(const Exception& e) {
  uint contextDepth = 0;

  Maybe<const Exception::Context&> contextPtr = e.getContext();
  for (;;) {
    KJ_IF_SOME(c, contextPtr) {
      ++contextDepth;
      contextPtr = c.next;
    } else {
      break;
    }
  }

  Array<String> contextText = heapArray<String>(contextDepth);

  contextDepth = 0;
  contextPtr = e.getContext();
  for (;;) {
    KJ_IF_SOME(c, contextPtr) {
      contextText[contextDepth++] =
          str(trimSourceFilename(c.file), ":", c.line, ": context: ", c.description, "\n");
      contextPtr = c.next;
    } else {
      break;
    }
  }

  // Note that we put "remote" before "stack" because trace frames are ordered callee before
  // caller, so this is the most natural presentation ordering.
  return str(strArray(contextText, ""),
             e.getFile(), ":", e.getLine(), ": ", e.getType(),
             e.getDescription() == nullptr ? "" : ": ", e.getDescription(),
             stringifyDetailIds(e),
             e.getRemoteTrace().size() > 0 ? "\nremote: " : "",
             e.getRemoteTrace(),
             e.getStackTrace().size() > 0 ? "\nstack: " : "",
             stringifyStackTraceAddresses(e.getStackTrace()),
             stringifyStackTrace(e.getStackTrace()));
}

static_assert(sizeof(kj::Exception) == sizeof(size_t),
    "exception type is too big, please keep it lean");

Exception::Exception(Type type, const char* file, int line, String description) noexcept {
  storage->file = trimSourceFilename(file).cStr();
  storage->line = line;
  storage->type = type;
  storage->description = mv(description);
}

Exception::Exception(Type type, String file, int line, String description) noexcept {
  storage->ownFile = kj::mv(file);
  storage->file = trimSourceFilename(storage->ownFile).cStr();
  storage->line = line;
  storage->type = type;
  storage->description = mv(description);
}

Exception Exception::clone() const noexcept {
  Exception copy(storage->type, storage->file, storage->line, heapString(storage->description));

  // An allocated empty filename still needs a copy; String compares equal to nullptr if empty.
  if (storage->ownFile.begin() != nullptr) {
    copy.storage->ownFile = heapString(storage->ownFile);
    copy.storage->file = trimSourceFilename(copy.storage->ownFile).cStr();
  }

  if (storage->remoteTrace != nullptr) {
    copy.storage->remoteTrace = kj::str(storage->remoteTrace);
  }

  copy.storage->trace.addAll(storage->trace);

  KJ_IF_SOME(c, storage->context) {
    copy.storage->context = heap(*c);
  }

  for (auto& detail: storage->details) {
    copy.storage->details.add(Detail {
      .id = detail.id,
      .value = kj::heapArray(detail.value.asPtr()),
    });
  }

  return copy;
}

Exception::~Exception() noexcept {}

Exception::Context::Context(const Context& other) noexcept
    : file(other.file), line(other.line), description(str(other.description)) {
  if (other.ownFile.begin() != nullptr) {
    ownFile = heapString(other.ownFile);
    file = ownFile.cStr();
  }
  KJ_IF_SOME(n, other.next) {
    next = heap(*n);
  }
}

void Exception::wrapContext(const char* file, int line, String&& description) {
  storage->context = heap<Context>(file, line, mv(description), mv(storage->context));
}

void Exception::wrapContext(String&& file, int line, String&& description) {
  storage->context = heap<Context>(mv(file), line, mv(description), mv(storage->context));
}

void Exception::extendTrace(uint ignoreCount, uint limit) {
  if (storage->isFullTrace) {
    // Awkward: extendTrace() was called twice without truncating in between. This should probably
    // be an error, but historically we didn't check for this so I'm hesitant to make it an error
    // now. We shouldn't actually extend the trace, though, as our current trace is presumably
    // rooted in main() and it'd be weird to append frames "above" that.
    // TODO(cleanup): Abort here and see what breaks?
    return;
  }

  auto newTrace = kj::getStackTrace(ignoreCount + 1 /* this frame */);
  newTrace.truncate(kj::min(static_cast<size_t>(limit), newTrace.size()));
  if (newTrace.size() > 0) {
    storage->trace.addAll(newTrace);
    storage->isFullTrace = true;
  }
}

void Exception::truncateCommonTrace() {
  if (storage->isFullTrace) {
    // We're truncating the common portion of the full trace, turning it back into a limited
    // trace.
    storage->isFullTrace = false;
  } else {
    // If the trace was never extended in the first place, trying to truncate it is at best a waste
    // of time and at worst might remove information for no reason. So, don't.
    //
    // This comes up in particular in coroutines, when the exception originated from a co_awaited
    // promise. In that case we manually add the one relevant frame to the trace, rather than
    // call extendTrace() just to have to truncate most of it again a moment later in the
    // unhandled_exception() callback.
    return;
  }

  if (storage->trace.size() > 0) {
    // Create a "reference" stack trace that is a little bit deeper than the one in the exception.
    auto refTrace = kj::getStackTrace(0);

    // We expect that the deepest frame in the exception's stack trace should be somewhere in our
    // own trace, since our own trace has a deeper limit. Search for it.
    for (uint i = refTrace.size(); i > 0; i--) {
      if (refTrace[i-1] == storage->trace[storage->trace.size()-1]) {
        // See how many frames match.
        for (uint j = 0; j < i; j++) {
          if (j >= storage->trace.size()) {
            // We matched the whole trace, apparently?
            storage->trace.clear();
            return;
          } else if (refTrace[i-j-1] != storage->trace[storage->trace.size()-j-1]) {
            // Found mismatching entry.

            // If we matched more than half of the reference trace, guess that this is in fact
            // the prefix we're looking for.
            if (j > refTrace.size() / 2) {
              // Delete the matching suffix.
              storage->trace.truncate(storage->trace.size() - j);
              return;
            }
          }
        }
      }
    }

    // No match. Ignore.
  }
}

void Exception::addTrace(void* ptr) {
  // TODO(cleanup): Abort here if isFullTrace is true, and see what breaks. This method only makes
  // sense to call on partial traces.

  storage->trace.add(ptr);
}

void Exception::addTraceHere() {
  addTrace(KJ_CALLING_ADDRESS());
}

kj::Maybe<kj::ArrayPtr<const byte>> Exception::getDetail(DetailTypeId typeId) const {
  for (auto& detail: storage->details) {
    if (detail.id == typeId) {
      return detail.value.asPtr();
    }
  }
  return kj::none;
}

kj::ArrayPtr<const Exception::Detail> Exception::getDetails() const {
  return storage->details.asPtr();
}

kj::Maybe<kj::Array<byte>> Exception::releaseDetail(DetailTypeId typeId) {
  for (auto& detail: storage->details) {
    if (detail.id == typeId) {
      kj::Array<byte> result = kj::mv(detail.value);
      if (&detail != &storage->details.back()) {
        detail = kj::mv(storage->details.back());
      }
      storage->details.removeLast();
      return kj::mv(result);
    }
  }
  return kj::none;
}

void Exception::setDetail(DetailTypeId typeId, kj::Array<byte> value) {
  for (auto& detail: storage->details) {
    if (detail.id == typeId) {
      detail.value = kj::mv(value);
      return;
    }
  }
  storage->details.add(Detail {
    .id = typeId,
    .value = kj::mv(value),
  });
}

namespace {

thread_local ExceptionImpl* currentException = nullptr;

void validateExceptionPointer(const ExceptionImpl* e) noexcept {
  // Occasionally in production we are seeing `currentException` have the value 1. Try to figure
  // this out...
  KJ_ASSERT(e == nullptr || reinterpret_cast<uintptr_t>(e) >= 4096,
      "detected bogus ExceptionImpl pointer", e);
}

}  // namespace

class ExceptionImpl: public Exception, public std::exception {
public:
  inline ExceptionImpl(Exception&& other): Exception(mv(other)) {
    insertIntoCurrentExceptions();
  }

  ~ExceptionImpl() noexcept {
    // Look for ourselves in the list.
    validateExceptionPointer(nextCurrentException);
    for (auto* ptr = &currentException; *ptr != nullptr; ptr = &(*ptr)->nextCurrentException) {
      if (*ptr == this) {
        *ptr = nextCurrentException;
        return;
      }
    }

    // Possibly the ExceptionImpl was destroyed on a different thread than created it? That's
    // pretty bad, we'd better abort.
    KJ_FAIL_ASSERT("ExceptionImpl not found on currentException list?");
  }

  const char* what() const noexcept override;

private:
  mutable String whatBuffer;
  ExceptionImpl* nextCurrentException = nullptr;

  void insertIntoCurrentExceptions() {
    nextCurrentException = currentException;
    validateExceptionPointer(nextCurrentException);
    currentException = this;
    validateExceptionPointer(currentException);
  }

  friend class InFlightExceptionIterator;
};

const char* ExceptionImpl::what() const noexcept {
  whatBuffer = str(*this);
  return whatBuffer.begin();
}

InFlightExceptionIterator::InFlightExceptionIterator()
    : ptr(currentException) {}

Maybe<const Exception&> InFlightExceptionIterator::next() {
  while (ptr != nullptr) {
    const ExceptionImpl *result = static_cast<const ExceptionImpl *>(ptr);
    validateExceptionPointer(result);
    ptr = result->nextCurrentException;
    if (!result->isMovedAway()) {
      return *result;
    }
    // this exception was by consumed kj::getCaughtExceptionAsKj, skip it
  }

  return kj::none;
}

kj::Exception getDestructionReason(void* traceSeparator, kj::Exception::Type defaultType,
    const char* defaultFile, int defaultLine, kj::StringPtr defaultDescription) {
  InFlightExceptionIterator iter;
  KJ_IF_SOME(e, iter.next()) {
    auto copy = e.clone();
    copy.truncateCommonTrace();
    return copy;
  } else {
    // Darn, use a generic exception.
    kj::Exception exception(defaultType, defaultFile, defaultLine,
        kj::heapString(defaultDescription));

    // Let's give some context on where the PromiseFulfiller was destroyed.
    exception.extendTrace(2, 16);

    // Add a separator that hopefully makes this understandable...
    exception.addTrace(traceSeparator);

    return exception;
  }
}

// =======================================================================================

namespace {

thread_local ExceptionCallback* threadLocalCallback = nullptr;

}  // namespace

void requireOnStack(void* ptr, kj::StringPtr description) {
#if defined(FUZZING_BUILD_MODE_UNSAFE_FOR_PRODUCTION) || \
    KJ_HAS_COMPILER_FEATURE(address_sanitizer) || \
    KJ_HAS_COMPILER_FEATURE(hwaddress_sanitizer) || \
    defined(__SANITIZE_ADDRESS__)
  // When using libfuzzer or ASAN, this sanity check may spurriously fail, so skip it.
#else
  char stackVar;
  ptrdiff_t offset = reinterpret_cast<char*>(ptr) - &stackVar;
  KJ_REQUIRE(offset < 65536 && offset > -65536,
            kj::str(description));
#endif
}

ExceptionCallback::ExceptionCallback(): next(getExceptionCallback()) {
  requireOnStack(this, "ExceptionCallback must be allocated on the stack.");
  threadLocalCallback = this;
}

ExceptionCallback::ExceptionCallback(ExceptionCallback& next): next(next) {}

ExceptionCallback::~ExceptionCallback() noexcept(false) {
  if (&next != this) {
    threadLocalCallback = &next;
  }
}

void ExceptionCallback::onException(Exception&& exception) {
  next.onException(mv(exception));
}

void ExceptionCallback::logMessage(
    LogSeverity severity, const char* file, int line, int contextDepth, String&& text) {
  next.logMessage(severity, file, line, contextDepth, mv(text));
}

ExceptionCallback::StackTraceMode ExceptionCallback::stackTraceMode() {
  return next.stackTraceMode();
}

Function<void(Function<void()>)> ExceptionCallback::getThreadInitializer() {
  return next.getThreadInitializer();
}

static void logException(LogSeverity severity, Exception&& e) {
  // We intentionally go back to the top exception callback on the stack because we don't want to
  // bypass whatever log processing is in effect.
  //
  // We intentionally don't log the context since it should get re-added by the exception callback
  // anyway.
  getExceptionCallback().logMessage(severity, e.getFile(), e.getLine(), 0, str(
      e.getType(), e.getDescription() == nullptr ? "" : ": ", e.getDescription(),
      stringifyDetailIds(e),
      e.getRemoteTrace().size() > 0 ? "\nremote: " : "",
      e.getRemoteTrace(),
      e.getStackTrace().size() > 0 ? "\nstack: " : "",
      stringifyStackTraceAddresses(e.getStackTrace()),
      stringifyStackTrace(e.getStackTrace()), "\n"));
}

class ExceptionCallback::RootExceptionCallback: public ExceptionCallback {
public:
  RootExceptionCallback(): ExceptionCallback(*this) {}

  void onException(Exception&& exception) override {
    throw ExceptionImpl(mv(exception));
  }

  void logMessage(LogSeverity severity, const char* file, int line, int contextDepth,
                  String&& text) override {
    text = str(kj::repeat('_', contextDepth), file, ":", line, ": ", severity, ": ",
               mv(text), '\n');

    StringPtr textPtr = text;

    while (textPtr != nullptr) {
      miniposix::ssize_t n = miniposix::write(STDERR_FILENO, textPtr.begin(), textPtr.size());
      if (n <= 0) {
        // stderr is broken.  Give up.
        return;
      }
      textPtr = textPtr.slice(n);
    }
  }

  StackTraceMode stackTraceMode() override {
#ifdef KJ_DEBUG
    return StackTraceMode::FULL;
#else
    return StackTraceMode::ADDRESS_ONLY;
#endif
  }

  Function<void(Function<void()>)> getThreadInitializer() override {
    return [](Function<void()> func) {
      // No initialization needed since RootExceptionCallback is automatically the root callback
      // for new threads.
      func();
    };
  }
};

ExceptionCallback& getExceptionCallback() {
  static auto defaultCallback = lsanIgnoreObjectAndReturn(
      new ExceptionCallback::RootExceptionCallback());
  // We allocate on the heap because some objects may throw in their destructors. If those objects
  // had static storage, they might get fully constructed before the root callback. If they however
  // then throw an exception during destruction, there would be a lifetime issue because their
  // destructor would end up getting registered after the root callback's destructor. One solution
  // is to just leak this pointer & allocate on first-use. The cost is that the initialization is
  // mildly more expensive (+ we need to annotate sanitizers to ignore the problem). A great
  // compiler annotation that would simply things would be one that allowed static variables to have
  // their destruction omitted wholesale. That would allow us to avoid the heap but still have the
  // same robust safety semantics leaking would give us. A practical alternative that could be
  // implemented without new compilers would be to define another static root callback in
  // RootExceptionCallback's destructor (+ a separate pointer to share its value with this
  // function). Since this would end up getting constructed during exit unwind, it would have the
  // nice property of effectively being guaranteed to be evicted last.
  //
  // All this being said, I came back to leaking the object is the easiest tweak here:
  //  * Can't go wrong
  //  * Easy to maintain
  //  * Throwing exceptions is bound to do be expensive and malloc-happy anyway, so the incremental
  //    cost of 1 heap allocation is minimal.
  //
  // TODO(cleanup): Harris has an excellent suggestion in
  //  https://github.com/capnproto/capnproto/pull/1255 that should ensure we initialize the root
  //  callback once on first use as a global & never destroy it.

  ExceptionCallback* scoped = threadLocalCallback;
  return scoped != nullptr ? *scoped : *defaultCallback;
}

void throwException(kj::Exception&& exception, uint ignoreCount) {
  if (ignoreCount != (uint)kj::maxValue) exception.extendTrace(ignoreCount + 1);
  getExceptionCallback().onException(kj::mv(exception));
  abort();
}

void throwFatalException(kj::Exception&& exception, uint ignoreCount) {
  // Same as throwException(), not a call to it, so that `ignoreCount` skips the same frames.
  if (ignoreCount != (uint)kj::maxValue) exception.extendTrace(ignoreCount + 1);
  getExceptionCallback().onException(kj::mv(exception));
  abort();
}

namespace _ {  // private

void rethrowUnlessUnwinding() {
  // We're in a `catch` block, where the exception being handled no longer counts as uncaught, so
  // this only counts other exceptions in flight.
  if (std::uncaught_exceptions() == 0) {
    // Not unwinding: let the exception continue as if it had not been caught. `throw;` rethrows
    // the same exception object, so the exception callbacks don't run again.
    throw;
  }
  logException(LogSeverity::ERROR, getCaughtExceptionAsKj());
}

}  // namespace _ (private)

void throwExceptionUnlessUnwinding(kj::Exception&& exception, uint ignoreCount) {
  if (ignoreCount != (uint)kj::maxValue) exception.extendTrace(ignoreCount + 1);
  if (std::uncaught_exceptions() == 0) {
    getExceptionCallback().onException(kj::mv(exception));
    abort();
  }

  // Another exception is unwinding the stack. Still pass the exception through the callback
  // chain exactly as if it had been thrown, so callbacks see it like any other exception, but log
  // what the chain throws instead of letting it escape. (`KJ_CONTEXT` is re-added when logging.)
  KJ_TRY {
    getExceptionCallback().onException(kj::mv(exception));
    abort();
  } KJ_CATCH(e) {
    logException(LogSeverity::ERROR, kj::mv(e));
  }
}

void throwRecoverableException(kj::Exception&& exception, uint ignoreCount) {
  // Same as throwExceptionUnlessUnwinding(), not a call to it, so that `ignoreCount` skips the same
  // frames.
  if (ignoreCount != (uint)kj::maxValue) exception.extendTrace(ignoreCount + 1);
  if (std::uncaught_exceptions() == 0) {
    getExceptionCallback().onException(kj::mv(exception));
    abort();
  }

  KJ_TRY {
    getExceptionCallback().onException(kj::mv(exception));
    abort();
  } KJ_CATCH(e) {
    logException(LogSeverity::ERROR, kj::mv(e));
  }
}

// =======================================================================================

uint UnwindDetector::uncaughtExceptionCount() {
  return std::uncaught_exceptions();
}

UnwindDetector::UnwindDetector(): uncaughtCount(uncaughtExceptionCount()) {}

bool UnwindDetector::isUnwinding() const {
  return uncaughtExceptionCount() > uncaughtCount;
}

void UnwindDetector::catchThrownExceptionAsSecondaryFault() const {
  // TODO(someday):  Attach the secondary exception to whatever primary exception is causing
  //   the unwind.  For now we just drop it on the floor as this is probably fine most of the
  //   time.
  getCaughtExceptionAsKj();
}

#if __GNUC__ && !KJ_NO_RTTI
static kj::String demangleTypeName(const char* name) {
  if (name == nullptr) return kj::heapString("(nil)");

  int status;
  char* buf = abi::__cxa_demangle(name, nullptr, nullptr, &status);
  kj::String result = kj::heapString(buf == nullptr ? name : buf);
  free(buf);
  return kj::mv(result);
}

kj::String getCaughtExceptionType() {
  return demangleTypeName(abi::__cxa_current_exception_type()->name());
}
#else
kj::String getCaughtExceptionType() {
  return kj::heapString("(unknown)");
}
#endif

namespace {

size_t sharedSuffixLength(kj::ArrayPtr<void* const> a, kj::ArrayPtr<void* const> b) {
  size_t result = 0;
  while (a.size() > 0 && b.size() > 0 && a.back() == b.back())  {
    ++result;
    a = a.first(a.size() - 1);
    b = b.first(b.size() - 1);
  }
  return result;
}

}  // namespace

kj::ArrayPtr<void* const> computeRelativeTrace(
    kj::ArrayPtr<void* const> trace, kj::ArrayPtr<void* const> relativeTo) {
  using miniposix::ssize_t;

  static constexpr size_t MIN_MATCH_LEN = 4;
  if (trace.size() < MIN_MATCH_LEN || relativeTo.size() < MIN_MATCH_LEN) {
    return trace;
  }

  kj::ArrayPtr<void* const> bestMatch = trace;
  uint bestMatchLen = MIN_MATCH_LEN - 1;  // must beat this to choose something else

  // `trace` and `relativeTrace` may have been truncated at different points. We iterate through
  // truncating various suffixes from one of the two and then seeing if the remaining suffixes
  // match.
  for (ssize_t i = -(ssize_t)(trace.size() - MIN_MATCH_LEN);
       i <= (ssize_t)(relativeTo.size() - MIN_MATCH_LEN);
       i++) {
    // Negative values truncate `trace`, positive values truncate `relativeTo`.
    kj::ArrayPtr<void* const> subtrace = trace.first(trace.size() - kj::max<ssize_t>(0, -i));
    kj::ArrayPtr<void* const> subrt = relativeTo
        .first(relativeTo.size() - kj::max<ssize_t>(0, i));

    uint matchLen = sharedSuffixLength(subtrace, subrt);
    if (matchLen > bestMatchLen) {
      bestMatchLen = matchLen;
      bestMatch = subtrace.first(subtrace.size() - matchLen + 1);
    }
  }

  return bestMatch;
}

kj::Exception getCaughtExceptionAsKj() {
  try {
    throw;
  } catch (Exception& e) {
    KJ_REQUIRE(!e.isMovedAway(), "getCaughtExceptionAsKj should be called at most once per catch");
    e.truncateCommonTrace();
    return kj::mv(e);
  } catch (CanceledException) {
    throw;
  } catch (std::bad_alloc& e) {
    return Exception(Exception::Type::OVERLOADED,
                     "(unknown)", -1, str("std::bad_alloc: ", e.what()));
  } catch (std::exception& e) {
    return Exception(Exception::Type::FAILED,
                     "(unknown)", -1, str("std::exception: ", e.what()));
  } catch (TopLevelProcessContext::CleanShutdownException) {
    throw;
  } catch (...) {
#if __GNUC__ && !KJ_NO_RTTI
    return Exception(Exception::Type::FAILED, "(unknown)", -1, str(
        "unknown non-KJ exception of type: ", getCaughtExceptionType()));
#else
    return Exception(Exception::Type::FAILED, "(unknown)", -1, str("unknown non-KJ exception"));
#endif
  }
}

}  // namespace kj
