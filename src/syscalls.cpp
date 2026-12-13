#include <cstddef>

extern "C" {

void* _sbrk(ptrdiff_t incr) {
    extern char end;
    static char* heap_end = &end;
    char* prev_heap_end = heap_end;
    heap_end += incr;
    return prev_heap_end;
}

int _write(int, const char*, int len) { return len; }
int _read(int, char*, int) { return 0; }
int _close(int) { return -1; }
int _fstat(int, void*) { return 0; }
int _isatty(int) { return 1; }
int _lseek(int, int, int) { return 0; }
int _kill(int, int) { return -1; }
int _getpid() { return 1; }

void _exit(int) {
    while (true) {}
}

} // extern "C"