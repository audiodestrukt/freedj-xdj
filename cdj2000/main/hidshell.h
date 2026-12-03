// FreeDJ's USB shell on the XDJ-1000MK2 (main/hidshell.cpp).
#pragma once
namespace hidshell {
void service();     // poll from the main loop
}
extern "C" void hidshell_tap(char c);   // the console, mirrored (scif.c)
