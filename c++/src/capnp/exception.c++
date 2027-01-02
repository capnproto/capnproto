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

#include "exception.h"
#include <kj/vector.h>

namespace kj {
namespace {
// KJ clones and destroys the context chain recursively. Bound its depth in both directions.
constexpr uint MAX_CONTEXT_DEPTH = 256;
}  // namespace

void serializeException(const Exception& exception, capnp::Exception::Builder builder) {
  builder.setType(static_cast<capnp::Exception::Type>(exception.getType()));
  Vector<const Exception::Context*> contexts;
  auto context = exception.getContext();
  while (contexts.size() < MAX_CONTEXT_DEPTH) {
    KJ_IF_SOME(c, context) {
      contexts.add(&c);
      context = c.next;
    } else {
      break;
    }
  }

  builder.setReason(exception.getDescription());
  builder.setFile(exception.getFile());
  builder.setLine(exception.getLine());
  if (exception.getRemoteTrace().size() > 0) builder.setTrace(exception.getRemoteTrace());
  if (contexts.size() > 0) {
    auto out = builder.initContext(contexts.size());
    for (auto i: kj::indices(contexts)) {
      out[i].setFile(contexts[i]->file);
      out[i].setLine(contexts[i]->line);
      out[i].setDescription(contexts[i]->description);
    }
  }

  auto details = exception.getDetails();
  if (details.size() > 0) {
    auto out = builder.initDetails(details.size());
    for (auto i: kj::indices(details)) {
      out[i].setDetailId(details[i].id);
      out[i].setData(details[i].value);
    }
  }
}

Exception deserializeException(capnp::Exception::Reader reader) {
  // Wire enums can contain arbitrary UInt16 values, unlike KJ's closed set of types.
  using Type = capnp::Exception::Type;
  auto type = Exception::Type::FAILED;
  switch (reader.getType()) {
    case Type::FAILED: break;
    case Type::OVERLOADED: type = Exception::Type::OVERLOADED; break;
    case Type::DISCONNECTED: type = Exception::Type::DISCONNECTED; break;
    case Type::UNIMPLEMENTED: type = Exception::Type::UNIMPLEMENTED; break;
  }

  Exception result(type, kj::str(reader.getFile()), reader.getLine(), kj::str(reader.getReason()));
  auto contexts = reader.getContext();
  // wrapContext() prepends, so start with the innermost retained frame.
  for (auto i = kj::min(contexts.size(), MAX_CONTEXT_DEPTH); i > 0; --i) {
    auto c = contexts[i - 1];
    result.wrapContext(kj::str(c.getFile()), c.getLine(), kj::str(c.getDescription()));
  }
  if (reader.hasTrace()) result.setRemoteTrace(kj::str(reader.getTrace()));
  for (auto detail: reader.getDetails()) {
    if (detail.hasData()) {
      result.setDetail(detail.getDetailId(), kj::heapArray(detail.getData()));
    }
  }
  return result;
}

}  // namespace kj
