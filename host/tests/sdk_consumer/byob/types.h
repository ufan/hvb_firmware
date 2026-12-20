// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0
#pragma once

// Deliberately collides in filename with <psb/types.h> to prove Psb::Sdk's
// INSTALL_INTERFACE (-I<prefix>/include) never shadows consumer "types.h".
struct ConsumerLocalTypes {
    int magic = 424242;
};
