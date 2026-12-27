// SPDX-License-Identifier: GPL-3.0-or-later

#include <openssl/ssl.h>
#include <stdio.h>

int main(void) {
    SSL_CTX *context = SSL_CTX_new(TLS_client_method());
    if (context == NULL) {
        return 1;
    }
    SSL_CTX_free(context);
    puts(OpenSSL_version(OPENSSL_VERSION));
    return OpenSSL_version_num() == OPENSSL_VERSION_NUMBER ? 0 : 1;
}
