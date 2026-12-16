#pragma once

#include <furi.h>
#include <nfc/protocols/nfc_protocol.h>
#include <nfc/protocols/mf_ultralight/mf_ultralight.h>
#include <nfc/protocols/legic_prime/legic_prime.h>

const char* nfc_cli_get_protocol_name(NfcProtocol protocol);
const char* nfc_cli_mf_ultralight_get_error(MfUltralightError error);
const char* nfc_cli_legic_prime_get_error(LegicPrimeError error);

void nfc_cli_format_array(
    const uint8_t* data,
    const size_t data_size,
    const char* header,
    FuriString* output);

void nfc_cli_printf_array(const uint8_t* data, const size_t data_size, const char* header);
