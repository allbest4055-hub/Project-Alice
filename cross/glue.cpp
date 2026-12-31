// small gaps between this toolkit's runtime and Microsoft's
#include <windows.h>
#include <time.h>
#include <initguid.h>
DEFINE_GUID(GUID_PROP_COMPOSING, 0xe12ac060, 0xaf15, 0x11d2, 0xaf,0xc5, 0x00,0x10,0x5a,0x27,0x99,0xb5);
extern "C" {
static int tz(long* s) { _tzset(); *s = _timezone; return 0; }
static int dl(int* h) { _tzset(); *h = _daylight; return 0; }
static unsigned int ab(unsigned int, unsigned int) { return 0; } // the crash log is written by the game itself
void* __imp__get_timezone = (void*)&tz;
void* __imp__get_daylight = (void*)&dl;
void* __imp__set_abort_behavior = (void*)&ab;
}
