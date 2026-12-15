//===-- ResourceScriptCppFilter.cpp ----------------------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===---------------------------------------------------------------------===//
//
// This file implements an interface defined in ResourceScriptCppFilter.h.
//
//===---------------------------------------------------------------------===//

#include "ResourceScriptCppFilter.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/Error.h"

#include <optional>
#include <string>

using namespace llvm;

namespace {

class Filter {
public:
  explicit Filter(StringRef Input) : Data(Input), DataLength(Input.size()) {}

  Expected<std::string> run();

private:
  // Parse the line and append any retained content to Output.
  Error parseLine(StringRef RawLine, std::string &Output);

  bool streamEof() const;

  StringRef Data;
  size_t DataLength;

  size_t Pos = 0;
  bool Outputting = true;
};

Expected<std::string> Filter::run() {
  std::string Output;
  Output.reserve(DataLength);

  // Skip a leading UTF-8 BOM so a #pragma on line 1 is recognized.
  if (Data.starts_with("\xef\xbb\xbf"))
    Pos = 3;

  while (!streamEof() && Pos != StringRef::npos) {
    size_t LineStart = Pos;
    Pos = Data.find_first_of("\r\n", Pos);
    Pos = Data.find_first_not_of("\r\n", Pos);
    StringRef Line = Data.take_front(Pos).drop_front(LineStart);

    if (Error Err = parseLine(Line, Output))
      return std::move(Err);
  }

  return Output;
}

Error Filter::parseLine(StringRef RawLine, std::string &Output) {
  StringRef Line = RawLine.ltrim();

  if (!Line.consume_front("#")) {
    // A normal content line, filtered according to the current mode.
    if (Outputting)
      Output += RawLine;
    return Error::success();
  }

  // Found a preprocessing directive line. Preserve #pragma code_page(...) as a
  // normalized directive for the parser (even inside included .h/.c files,
  // matching rc.exe), and filter out all other directives.
  StringRef Directive = Line.ltrim(" \t");
  if (Directive.consume_front_insensitive("pragma") && !Directive.empty() &&
      (Directive.front() == ' ' || Directive.front() == '\t')) {
    Directive = Directive.ltrim(" \t");
    if (Directive.consume_front_insensitive("code_page") &&
        (Directive.empty() ||
         (!isAlnum(Directive.front()) && Directive.front() != '_'))) {
      Directive = Directive.rtrim(" \t\r\n").ltrim(" \t");
      if (!Directive.consume_front("("))
        return make_error<StringError>(
            "Invalid #pragma code_page directive: expected '('",
            inconvertibleErrorCode());
      Directive = Directive.ltrim(" \t");

      std::optional<uint64_t> CodePage;
      if (Directive.consume_front_insensitive("default")) {
        if (!Directive.empty() &&
            (isAlnum(Directive.front()) || Directive.front() == '_'))
          return make_error<StringError>("Invalid #pragma code_page directive",
                                         inconvertibleErrorCode());
      } else {
        uint64_t Value = 0;
        unsigned Radix = Directive.starts_with_insensitive("0x") ? 0 : 10;
        if (Directive.consumeInteger(Radix, Value))
          return make_error<StringError>(
              "Invalid #pragma code_page directive: expected code page or "
              "'default'",
              inconvertibleErrorCode());
        CodePage = Value;
      }

      Directive = Directive.ltrim(" \t");
      if (!Directive.consume_front(")"))
        return make_error<StringError>(
            "Invalid #pragma code_page directive: expected ')'",
            inconvertibleErrorCode());

      Directive = Directive.ltrim(" \t");
      while (Directive.consume_front("/*")) {
        size_t EndComment = Directive.find("*/");
        if (EndComment == StringRef::npos)
          return make_error<StringError>(
              "Invalid #pragma code_page directive: unclosed comment",
              inconvertibleErrorCode());
        Directive = Directive.drop_front(EndComment + 2).ltrim(" \t");
      }
      if (!Directive.empty() && !Directive.starts_with("//"))
        return make_error<StringError>(
            "Invalid #pragma code_page directive: unexpected trailing tokens",
            inconvertibleErrorCode());

      if (CodePage) {
        if (*CodePage > 0xffff)
          return make_error<StringError>(
              "Invalid code page: " + Twine(*CodePage),
              inconvertibleErrorCode());
        Output += "#pragma code_page(" + std::to_string(*CodePage) + ")\n";
      } else {
        Output += "#pragma code_page(default)\n";
      }
      return Error::success();
    }
    return Error::success();
  }

  Line.consume_front("line");
  if (!Line.starts_with(" "))
    return Error::success(); // Not a line directive (pragma etc).

  // #line 123 "path/file.h"
  // # 123 "path/file.h" 1

  Line =
      Line.ltrim(); // There could be multiple spaces after the #line directive

  size_t N;
  if (Line.consumeInteger(10, N)) // Returns true to signify an error
    return Error::success();

  Line = Line.ltrim();

  if (!Line.consume_front("\""))
    return Error::success(); // Malformed line, no quote found.

  // Split the string at the last quote (in case the path name had
  // escaped quotes as well).
  Line = Line.rsplit('"').first;

  StringRef Ext = Line.rsplit('.').second;

  if (Ext.equals_insensitive("h") || Ext.equals_insensitive("c")) {
    Outputting = false;
  } else {
    Outputting = true;
  }

  return Error::success();
}

bool Filter::streamEof() const { return Pos == DataLength; }

} // anonymous namespace

namespace llvm {

Expected<std::string> filterCppOutput(StringRef Input) {
  return Filter(Input).run();
}

} // namespace llvm
