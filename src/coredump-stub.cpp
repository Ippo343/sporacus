// The SDK's panic handler calls this unconditionally; build-scripts/drop_coredump.py unlinks the
// real component. The panic still prints its backtrace and reboots.
#if defined(ARDUINO_ARCH_ESP32)
extern "C" void esp_core_dump_write(void*) {}
#endif
