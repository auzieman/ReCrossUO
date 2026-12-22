// SPDX-License-Identifier: AGPL-3.0-or-later
// SPDX-FileCopyrightText: 2020 Danny Angelo Carminati Grein

// TabMacros: the macro list, the actions

#pragma once

namespace xuoassist {

void TabMacros_Draw();
// Hotbar "New macro": appends a fresh macro, selects it in the Macros tab
// and asks the shell to bring that tab forward; returns its index.
int TabMacros_NewMacroFocused();

} // namespace xuoassist

