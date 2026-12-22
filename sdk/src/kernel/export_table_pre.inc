/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2021 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#define XE_EXPORT(module, ordinal, name, type) \
  rex::runtime::Export(ordinal, rex::runtime::Export::Type::type, #name)

#define FLAG(t) kXEKernelExportFlag##t
