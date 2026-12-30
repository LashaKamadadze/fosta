// How the OpenPGP and S/MIME parts tell what is wrong.
#pragma once
#include "pim/pim.h"

const char *tr(const char *english) __attribute__((format_arg(1))); // the application's
// Whole letters only: names from keys are cut to length in the middle of one, and other alphabets need two or three bytes
void crypt_say(char *out, size_t max, const char *fmt, ...) PRINTF(3, 4);
#define CRYPT_SAY(err, ...) crypt_say(err, CRYPT_ERR, __VA_ARGS__)
// A verdict with its reason as a number; the same for the texts that ask for a passphrase
#define CRYPT_TELL(result, reason, ...) ((result)->why = (reason), crypt_say((result)->error, sizeof (result)->error, __VA_ARGS__))
