// 每个函数只调用一个方法，编译成汇编后取 vtable 偏移，与 KC 里 IOUSBHostDevice 的 vtable 对照
#include <IOKit/usb/IOUSBHostDevice.h>
extern "C" bool t_open(IOUSBHostDevice *d, IOService *c) { return d->open(c); }
extern "C" void t_close(IOUSBHostDevice *d, IOService *c) { d->close(c); }
extern "C" IOReturn t_req(IOUSBHostDevice *d, IOService *c, StandardUSB::DeviceRequest &q, void *b, uint32_t &n) { return d->deviceRequest(c, q, b, n, 500); }
extern "C" IOReturn t_reset(IOUSBHostDevice *d) { return d->reset(); }
extern "C" OSIterator *t_children(IOUSBHostDevice *d) { return d->getChildIterator(gIOServicePlane); }
extern "C" OSObject *t_getprop(IOUSBHostDevice *d) { return d->getProperty("x"); }
extern "C" const char *t_getname(IOUSBHostDevice *d) { return d->getName(); }
extern "C" void t_retain(IOUSBHostDevice *d) { d->retain(); }
extern "C" void t_release(IOUSBHostDevice *d) { d->release(); }
extern "C" IOReturn t_reqprobe(IOService *s) { return s->requestProbe(1); }
extern "C" IONotifier *t_reginterest(IOService *s, const OSSymbol *t, IOServiceInterestHandler h) { return s->registerInterest(t, h, nullptr, nullptr); }
extern "C" IOReturn t_quiet(IOUSBHostDevice *d) { return d->waitQuiet(1ULL); }
