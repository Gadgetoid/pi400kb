#include <pthread.h>
#include <stdbool.h>

#ifndef HOOK_PATH
#define HOOK_PATH "/home/pi/pi400kb/hook.sh"
#endif

int main(int argc, char **argv);
void sendHIDReport();
