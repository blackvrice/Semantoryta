#include <semantoryta/ffi/semantoryta.h>
#include <stdio.h>
int main(void) {
    printf("C ABI %u, Semantoryta %s\n", semantoryta_abi_version(), semantoryta_version_string());
    return semantoryta_abi_version() == SEMANTORYTA_ABI_VERSION ? 0 : 1;
}
