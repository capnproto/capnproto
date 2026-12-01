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

#if _WIN32 || __CYGWIN__
#include "win32-api-version.h"
#endif

#include "debug.h"
#include <stdlib.h>
#include <ctype.h>
#include <string.h>
#include <errno.h>

#if _WIN32 || __CYGWIN__
#if !__CYGWIN__
#define strerror_r(errno,buf,len) strerror_s(buf,len,errno)
#endif
#include <windows.h>
#include "windows-sanity.h"
#include "encoding.h"
#include <wchar.h>
#endif

namespace kj {
namespace _ {  // private

LogSeverity Debug::minSeverity = LogSeverity::WARNING;

namespace {

Exception::Type typeOfErrno(int error) {
  switch (error) {
#ifdef EDQUOT
    case EDQUOT:
#endif
#ifdef EMFILE
    case EMFILE:
#endif
#ifdef ENFILE
    case ENFILE:
#endif
#ifdef ENOBUFS
    case ENOBUFS:
#endif
#ifdef ENOLCK
    case ENOLCK:
#endif
#ifdef ENOMEM
    case ENOMEM:
#endif
#ifdef ENOSPC
    case ENOSPC:
#endif
#ifdef ETIMEDOUT
    case ETIMEDOUT:
#endif
#ifdef EUSERS
    case EUSERS:
#endif
      return Exception::Type::OVERLOADED;

#ifdef ENOTCONN
    case ENOTCONN:
#endif
#ifdef ECONNABORTED
    case ECONNABORTED:
#endif
#ifdef ECONNREFUSED
    case ECONNREFUSED:
#endif
#ifdef ECONNRESET
    case ECONNRESET:
#endif
#ifdef EHOSTDOWN
    case EHOSTDOWN:
#endif
#ifdef EHOSTUNREACH
    case EHOSTUNREACH:
#endif
#ifdef ENETDOWN
    case ENETDOWN:
#endif
#ifdef ENETRESET
    case ENETRESET:
#endif
#ifdef ENETUNREACH
    case ENETUNREACH:
#endif
#ifdef ENONET
    case ENONET:
#endif
#ifdef EPIPE
    case EPIPE:
#endif
      return Exception::Type::DISCONNECTED;

#ifdef ENOSYS
    case ENOSYS:
#endif
#ifdef ENOTSUP
    case ENOTSUP:
#endif
#if defined(EOPNOTSUPP) && EOPNOTSUPP != ENOTSUP
    case EOPNOTSUPP:
#endif
#ifdef ENOPROTOOPT
    case ENOPROTOOPT:
#endif
#ifdef ENOTSOCK
    // This is really saying "syscall not implemented for non-sockets".
    case ENOTSOCK:
#endif
      return Exception::Type::UNIMPLEMENTED;

    default:
      return Exception::Type::FAILED;
  }
}

#if _WIN32 || __CYGWIN__

Exception::Type typeOfWin32Error(DWORD error) {
  // Winsock and Win32 have separate spellings for most of these conditions, and which one a given
  // failure reports depends on how it was discovered: a direct Winsock call yields WSAE*, while an
  // overlapped operation's completion status yields ERROR_*. Both spellings must be classified.
  switch (error) {
    // TODO(someday): This needs more work.

    case WSAETIMEDOUT:
    case ERROR_SEM_TIMEOUT:
      return Exception::Type::OVERLOADED;

    case WSAENOTCONN:
    case WSAECONNABORTED:
    case WSAECONNREFUSED:
    case WSAECONNRESET:
    case WSAEHOSTDOWN:
    case WSAEHOSTUNREACH:
    case WSAENETDOWN:
    case WSAENETRESET:
    case WSAENETUNREACH:
    case WSAESHUTDOWN:
    case ERROR_NETNAME_DELETED:  // What a reset connection looks like to overlapped I/O.
    case ERROR_CONNECTION_ABORTED:
    case ERROR_CONNECTION_REFUSED:
    case ERROR_CONNECTION_INVALID:
    case ERROR_HOST_UNREACHABLE:
    case ERROR_NETWORK_UNREACHABLE:
    case ERROR_PORT_UNREACHABLE:
    case ERROR_BROKEN_PIPE:
    case ERROR_NO_DATA:
    case ERROR_PIPE_NOT_CONNECTED:
      return Exception::Type::DISCONNECTED;

    case WSAEOPNOTSUPP:
    case WSAENOPROTOOPT:
    case WSAENOTSOCK:    // This is really saying "syscall not implemented for non-sockets".
      return Exception::Type::UNIMPLEMENTED;

    default:
      return Exception::Type::FAILED;
  }
}

#endif  // _WIN32

enum DescriptionStyle {
  LOG,
  ASSERTION,
  SYSCALL
};

String stringify(const Debug::Arg& arg) {
  return arg.stringify(arg.value);
}

bool needsLabel(ArrayPtr<const char> argName) {
  // Whether the description shows an argument's name before its value. Literals and `kj::str()`
  // calls are shown as is.
  return argName.size() > 0 && argName[0] != '\"' && !argName.startsWith("kj::str("_kjc);
}

constexpr size_t STACK_ARGS = 4;
// Most checks and log messages have at most this many arguments, which are stringified into an
// array on the stack. (Every element is constructed and destroyed, so it shouldn't be bigger.)
// More are stringified into an array on the heap.

String makeDescriptionImpl(DescriptionStyle style, const char* code, int errorNumber,
                           const char* sysErrorString, const char* macroArgs,
                           ArrayPtr<const Debug::Arg> args,
                           const Debug::Comparison* comparison = nullptr) {
  // Stringifies `args` and describes them, labeled with their names parsed from `macroArgs`.
  // `comparison` is the condition of a failed ASSERTION if it's shown (see
  // Debug::ConditionFailed). It's shown in brackets after the condition's text, e.g.
  // "expected a == b [1 == 2]", unless its text is "false", which adds nothing.

  if (style == ASSERTION && *code == '\0') {
    // A check without a condition, e.g. KJ_FAIL_ASSERT(), is described by its arguments alone.
    style = LOG;
  }

  if (style == LOG && args.size() == 1) {
    // A lone argument needs no delimiter, so if it needs no label either, e.g.
    // `KJ_EXCEPTION(FAILED, "foo")`, it's described as is. Skip parsing the macro's arguments.
    while (isspace(*macroArgs)) ++macroArgs;
    if (!needsLabel(StringPtr(macroArgs))) {
      return stringify(args[0]);
    }
  }

  // Stringify the comparison before the arguments: its operands may refer to variables that
  // stringifying an argument changes, and it should show the values that were compared.
  String comparisonValue = style == ASSERTION && comparison != nullptr
      ? stringifyDebugComparison(*comparison) : String();
  if (comparisonValue == "false") {
    comparisonValue = String();
  }

  SmallArray<String, STACK_ARGS> argValues(args.size());
  for (auto i: kj::indices(args)) {
    argValues[i] = stringify(args[i]);
  }

  SmallArray<ArrayPtr<const char>, 8> argNames(argValues.size());

  if (argValues.size() > 0) {
    size_t index = 0;
    const char* start = macroArgs;
    while (isspace(*start)) ++start;
    const char* pos = start;
    uint depth = 0;
    bool quoted = false;
    while (char c = *pos++) {
      if (quoted) {
        if (c == '\\' && *pos != '\0') {
          ++pos;
        } else if (c == '\"') {
          quoted = false;
        }
      } else {
        if (c == '(') {
          ++depth;
        } else if (c == ')') {
          --depth;
        } else if (c == '\"') {
          quoted = true;
        } else if (c == ',' && depth == 0) {
          if (index < argValues.size()) {
            argNames[index++] = arrayPtr(start, pos - 1);
          }
          while (isspace(*pos)) ++pos;
          start = pos;
          if (*pos == '\0') {
            // ignore trailing comma
            break;
          }
        }
      }
    }
    if (index < argValues.size()) {
      argNames[index++] = arrayPtr(start, pos - 1);
    }

    if (index != argValues.size()) {
      getExceptionCallback().logMessage(LogSeverity::ERROR, __FILE__, __LINE__, 0,
          str("Failed to parse logging macro args into ",
              argValues.size(), " names: ", macroArgs, '\n'));
    }
  }

  if (style == SYSCALL) {
    // Strip off leading "foo = " from code, since callers will sometimes write things like:
    //   ssize_t n;
    //   KJ_SYSCALL(n = read(fd, buffer, sizeof(buffer)));
    //   return std::string(buffer, n);
    const char* equalsPos = strchr(code, '=');
    if (equalsPos != nullptr && equalsPos[1] != '=') {
      code = equalsPos + 1;
      while (isspace(*code)) ++code;
    }
  }

  {
    StringPtr expected = "expected ";
    StringPtr codeArray = style == LOG ? nullptr : StringPtr(code);
    StringPtr sep = " = ";
    StringPtr delim = "; ";
    StringPtr colon = ": ";
    StringPtr openBracket = " [";
    StringPtr closeBracket = "]";

    StringPtr sysErrorArray;
// On android before marshmallow only the posix version of stderror_r was
// available, even with __USE_GNU.
#if __USE_GNU && !(defined(__ANDROID_API__) && __ANDROID_API__ < 23)
    char buffer[256]{};
    if (style == SYSCALL) {
      if (sysErrorString == nullptr) {
        sysErrorArray = strerror_r(errorNumber, buffer, sizeof(buffer));
      } else {
        sysErrorArray = sysErrorString;
      }
    }
#else
    char buffer[256];
    if (style == SYSCALL) {
      if (sysErrorString == nullptr) {
        strerror_r(errorNumber, buffer, sizeof(buffer));
        sysErrorArray = buffer;
      } else {
        sysErrorArray = sysErrorString;
      }
    }
#endif

    size_t totalSize = 0;
    switch (style) {
      case LOG:
        break;
      case ASSERTION:
        totalSize += expected.size() + codeArray.size();
        if (comparisonValue.size() > 0) {
          totalSize += openBracket.size() + comparisonValue.size() + closeBracket.size();
        }
        break;
      case SYSCALL:
        totalSize += codeArray.size() + colon.size() + sysErrorArray.size();
        break;
    }

    for (size_t i = 0; i < argValues.size(); i++) {
      if (i > 0 || style != LOG) {
        totalSize += delim.size();
      }
      if (needsLabel(argNames[i])) {
        totalSize += argNames[i].size() + sep.size();
      }
      totalSize += argValues[i].size();
    }

    String result = heapString(totalSize);
    char* pos = result.begin();

    switch (style) {
      case LOG:
        break;
      case ASSERTION:
        pos = _::fill(pos, expected, codeArray);
        if (comparisonValue.size() > 0) {
          // The value of the shown condition, e.g. the operands of a comparison, follows the
          // condition's text in brackets: "expected a == b [1 == 2]". It's empty if the condition
          // isn't shown (see Debug::ConditionFailed) or its text is "false".
          pos = _::fill(pos, openBracket, comparisonValue, closeBracket);
        }
        break;
      case SYSCALL:
        pos = _::fill(pos, codeArray, colon, sysErrorArray);
        break;
    }

    for (size_t i = 0; i < argValues.size(); i++) {
      if (i > 0 || style != LOG) {
        pos = _::fill(pos, delim);
      }
      if (needsLabel(argNames[i])) {
        pos = _::fill(pos, argNames[i], sep);
      }
      pos = _::fill(pos, argValues[i]);
    }

    return result;
  }
}

Debug::Site unpack(PackedSite site) {
  // Splits a KJ_PACKED_SITE_ literal into its fields.
  //
  // The literal holds no sizes, only the fields, each followed by a NUL, so they are found with
  // strlen(). That keeps the literal small and the call site to one pointer, and the scan only
  // runs on the failure path, after the check has failed. It can't overrun: a PackedSite is only
  // made by KJ_PACKED_SITE_ (kj::_ is private), whose literal the compiler builds from
  // `__FILE__`, `__LINE__` and stringized macro arguments, never from data that the program
  // reads. So it always has exactly four fields, the last ended by the literal's own NUL, and no
  // field contains a NUL of its own, as stringizing escapes any in the macro's arguments.
  auto next = [](const char* field) { return field + strlen(field) + 1; };
  const char* file = site.text;
  const char* lineText = next(file);
  const char* condition = next(lineText);
  const char* macroArgs = next(condition);

  uint line = 0;
  for (const char* digit = lineText; *digit >= '0' && *digit <= '9'; ++digit) {
    line = line * 10 + (*digit - '0');
  }

  return { file, static_cast<int>(line), condition, macroArgs };
}

}  // namespace

void Debug::logInternal(const char* file, int line, LogSeverity severity, const char* macroArgs,
                        ArrayPtr<const Arg> args) {
  getExceptionCallback().logMessage(severity, trimSourceFilename(file).cStr(), line, 0,
      makeDescriptionInternal(macroArgs, args));
}

void Debug::logFailedCheckInternal(LogSeverity severity, const Exception& failure) {
  getExceptionCallback().logMessage(severity, failure.getFile(), failure.getLine(), 0,
      str("failed: ", failure.getDescription()));
}

Exception Debug::makeFailure(const Site& site, Exception::Type type, ArrayPtr<const Arg> args,
                             const Comparison* comparison) {
  return Exception(type, site.file, site.line,
      makeDescriptionImpl(ASSERTION, site.condition, 0, nullptr, site.macroArgs, args,
                          comparison));
}

Exception Debug::makeFailure(const Site& site, int osErrorNumber, ArrayPtr<const Arg> args) {
  return Exception(typeOfErrno(osErrorNumber), site.file, site.line,
      makeDescriptionImpl(SYSCALL, site.condition, osErrorNumber, nullptr, site.macroArgs, args));
}

#if _WIN32 || __CYGWIN__
Exception Debug::makeFailure(const Site& site, Win32Result osErrorNumber,
                             ArrayPtr<const Arg> args) {
  LPVOID ptr;
  // TODO(someday): Why doesn't this work for winsock errors?
  DWORD result = FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER |
                                FORMAT_MESSAGE_FROM_SYSTEM |
                                FORMAT_MESSAGE_IGNORE_INSERTS,
                                NULL, osErrorNumber.number,
                                MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
                                (LPWSTR) &ptr, 0, NULL);

  String message;
  if (result > 0) {
    KJ_DEFER(LocalFree(ptr));
    const wchar_t* desc = reinterpret_cast<wchar_t*>(ptr);
    size_t len = wcslen(desc);
    if (len > 0 && desc[len-1] == '\n') --len;
    if (len > 0 && desc[len-1] == '\r') --len;
    message = kj::str('#', osErrorNumber.number, ' ',
        decodeWideString(arrayPtr(desc, len)));
  } else {
    message = kj::str("win32 error code: ", osErrorNumber.number);
  }

  return Exception(typeOfWin32Error(osErrorNumber.number), site.file, site.line,
      makeDescriptionImpl(SYSCALL, site.condition, 0, message.cStr(),
                          site.macroArgs, args));
}
#endif

Exception Debug::makeFailure(PackedSite site, Exception::Type type, ArrayPtr<const Arg> args,
                             const Comparison* comparison) {
  return makeFailure(unpack(site), type, args, comparison);
}

Exception Debug::makeFailure(PackedSite site, int osErrorNumber, ArrayPtr<const Arg> args) {
  return makeFailure(unpack(site), osErrorNumber, args);
}

Exception Debug::makeFailure(PackedSite site, FailedSyscall code, ArrayPtr<const Arg> args) {
  Site unpacked = unpack(site);
  unpacked.condition = code.call;
  return makeFailure(unpacked, code.errorNumber, args);
}

#if _WIN32 || __CYGWIN__
Exception Debug::makeFailure(PackedSite site, Win32Result osErrorNumber,
                             ArrayPtr<const Arg> args) {
  return makeFailure(unpack(site), osErrorNumber, args);
}

Exception Debug::makeFailure(PackedSite site, FailedWin32 code, ArrayPtr<const Arg> args) {
  Site unpacked = unpack(site);
  unpacked.condition = code.call;
  return makeFailure(unpacked, code.result, args);
}
#endif

String stringifyDebugComparison(const Debug::Comparison& comparison) {
  if (comparison.right.stringify == nullptr) {
    // A condition that isn't a comparison.
    return stringify(comparison.left);
  }
  String left = stringify(comparison.left);
  String right = stringify(comparison.right);
  return str(left, comparison.op, right);
}

String Debug::makeDescriptionInternal(const char* macroArgs, ArrayPtr<const Arg> args) {
  return makeDescriptionImpl(LOG, nullptr, 0, nullptr, macroArgs, args);
}

int Debug::getOsErrorNumber(bool nonblocking) {
  int result = errno;

  // On many systems, EAGAIN and EWOULDBLOCK have the same value, but this is not strictly required
  // by POSIX, so we need to check both.
  return result == EINTR ? -1
       : nonblocking && (result == EAGAIN || result == EWOULDBLOCK) ? 0
       : result;
}

#if _WIN32 || __CYGWIN__
uint Debug::getWin32ErrorCode() {
  return ::GetLastError();
}
#endif

Debug::Context::Context(): logged(false) {}
Debug::Context::~Context() noexcept(false) {}

Maybe<Debug::Context::Value> Debug::Context::ensureInitialized() {
  if (evaluationFailed || evaluating) {
    // Either a previous evaluation attempt threw, or we are being called re-entrantly from within
    // evaluate() itself (because evaluating the context parameters threw an exception, which
    // re-entered the exception callback chain -- see the comments in debug.h). In either case we
    // must drop the context to avoid infinite recursion / stack overflow.
    evaluationFailed = true;
    return kj::none;
  }

  if (value == kj::none) {
    // Evaluating the context parameters could itself throw (e.g. if a parameter's stringification
    // throws). We must catch such exceptions here; otherwise the thrown exception would re-enter
    // this same Context callback, calling ensureInitialized() again, leading to infinite recursion
    // and eventually a stack overflow. If evaluation throws, `value` won't be set and we'll drop
    // the context below.
    evaluating = true;
    KJ_DEFER(evaluating = false);
    kj::runCatchingExceptions([&]() {
      value = evaluate();
    });
  }

  KJ_IF_SOME(v, value) {
    return Value(v.file, v.line, heapString(v.description));
  } else {
    // Our attempt to call `evaluate()` must have thrown an exception. Drop the context.
    evaluationFailed = true;
    return kj::none;
  }
}

void Debug::Context::onException(Exception&& exception) {
  KJ_IF_SOME(v, ensureInitialized()) {
    exception.wrapContext(v.file, v.line, mv(v.description));
  }
  next.onException(kj::mv(exception));
}
void Debug::Context::logMessage(LogSeverity severity, const char* file, int line, int contextDepth,
                                String&& text) {
  if (!logged) {
    KJ_IF_SOME(v, ensureInitialized()) {
      next.logMessage(LogSeverity::INFO, trimSourceFilename(v.file).cStr(), v.line, 0,
                      str("context: ", mv(v.description), '\n'));
    }
    logged = true;
  }

  next.logMessage(severity, file, line, contextDepth + 1, mv(text));
}

}  // namespace _ (private)
}  // namespace kj
