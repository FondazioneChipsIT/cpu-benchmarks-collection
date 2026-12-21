/* SPDX-License-Identifier: BSD-2-Clause */

/*
 * magia_plugin: entry point of the MAGIA offload plugin (magia_plugin.cpp),
 * as createPlugin_<name>() of an LLVM 23 plugin, but returning a static
 * object. The plugin is initialized by its first user (rtl.cpp).
 *
 * Copyright (C) 2026 Chips-IT
 */

#ifndef OMPTARGET_MAGIA_PLUGIN_H
#define OMPTARGET_MAGIA_PLUGIN_H

#include "PluginInterface.h"

namespace omptarget {
namespace plugin {

GenericPluginTy &magiaPlugin();

} // namespace plugin
} // namespace omptarget

#endif /* OMPTARGET_MAGIA_PLUGIN_H */
