#pragma once
#include "base/base.h"
typedef enum { TPM_NONE, TPM_OK, TPM_SILENT } TpmAnswer; // none we may use; an answer; it is there but did not answer now
TpmAnswer tpm_derive(const u8 label[32], u8 out[32]); // the same answer every time on this machine; takes some 0.2 s
TpmAnswer tpm_talk(const u8 label[32], u8 out[32], double until); // the conversation itself: on a device it may last much longer than until
extern double tpm_patience; // seconds
extern const char *secret_tpm_path; // a device, or a socket for tests
