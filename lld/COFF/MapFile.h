//===- MapFile.h ------------------------------------------------*- C++ -*-===//
//
// Part of the LLVM Project, under the Apache License v2.0 with LLVM Exceptions.
// See https://llvm.org/LICENSE.txt for license information.
// SPDX-License-Identifier: Apache-2.0 WITH LLVM-exception
//
//===----------------------------------------------------------------------===//

#ifndef LLD_COFF_MAPFILE_H
#define LLD_COFF_MAPFILE_H

#include <string>

namespace lld::coff {
class COFFLinkerContext;
std::string formatMapFile(COFFLinkerContext &ctx);
void writeMapFile(COFFLinkerContext &ctx);
}

#endif
