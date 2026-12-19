#pragma once
#include <windows.h>
// Makes an H.264 copy of a video or GIF, without sound, at a constant rate and no larger than needed to fill a monitor of
// that size. Progress gets a percentage and returns false to cancel (the result is then E_ABORT). COM must be initialised.
HRESULT Import(const wchar_t* from, const wchar_t* to, SIZE monitor, bool (*progress)(int percent));
