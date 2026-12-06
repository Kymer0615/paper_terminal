// The device clipboard (PT_CLIPBOARD): filled by a touch selection or by the host (OSC 52),
// pasted with the touch keyboard's Paste key (or a BBQ20KBD PASTE key-map action) and shown or set
// with the console's "clip" command.
#pragma once

#include <Arduino.h>

namespace term {

String& clipboard();
void paste_clipboard();  // into the SSH session or the local console

}  // namespace term
