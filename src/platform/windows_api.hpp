#pragma once
// Winsock 2 precisa vir antes de windows.h. Não deixar macros do SDK atingirem a geometria ou o Vulkan.
#include <winsock2.h>
#include <windows.h>
#undef near
#undef far
#undef small
#undef interface
#undef MemoryBarrier
#undef DrawText
#undef GetObject
#undef CreateWindow
#undef ERROR
