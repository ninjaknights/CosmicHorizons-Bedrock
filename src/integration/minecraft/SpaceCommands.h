#pragma once

namespace cosmos {
// Registers /spacespeed and /planet on the server-side command registry. Call from ServerCommandRegisterEvent,
// after LeviLamina has cleared and rebuilt its own commands.
void registerSpaceCommands();
}
