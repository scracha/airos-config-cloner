#include "common.h"

/**
 * Get the path to the encrypted credentials file.
 * Stored in %APPDATA%\AirOSCloner\credentials.dat
 */
bool creds_get_path(char *buf, size_t bufsize)
{
    char appdata[MAX_PATH];

    if (FAILED(SHGetFolderPathA(NULL, CSIDL_APPDATA, NULL, 0, appdata)))
        return false;

    snprintf(buf, bufsize, "%s\\AirOSCloner", appdata);

    /* Create directory if it doesn't exist */
    CreateDirectoryA(buf, NULL);

    snprintf(buf, bufsize, "%s\\AirOSCloner\\credentials.dat", appdata);
    return true;
}

/**
 * Save credentials encrypted with Windows DPAPI.
 * Only the current user can decrypt them.
 */
bool creds_save(const StoredCredentials *creds)
{
    char filepath[MAX_PATH];
    DATA_BLOB input, output;
    HANDLE hFile;
    DWORD written;
    bool success = false;

    if (!creds_get_path(filepath, sizeof(filepath)))
        return false;

    /* Encrypt the struct with DPAPI */
    input.pbData = (BYTE *)creds;
    input.cbData = (DWORD)sizeof(StoredCredentials);

    if (!CryptProtectData(&input, L"AirOS Cloner Credentials", NULL, NULL, NULL,
                          CRYPTPROTECT_UI_FORBIDDEN, &output)) {
        return false;
    }

    /* Write encrypted blob to file */
    hFile = CreateFileA(filepath, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                        FILE_ATTRIBUTE_NORMAL, NULL);
    if (hFile == INVALID_HANDLE_VALUE) {
        LocalFree(output.pbData);
        return false;
    }

    /* Write size first, then data */
    if (WriteFile(hFile, &output.cbData, sizeof(DWORD), &written, NULL) &&
        WriteFile(hFile, output.pbData, output.cbData, &written, NULL)) {
        success = true;
    }

    CloseHandle(hFile);
    LocalFree(output.pbData);
    return success;
}

/**
 * Load and decrypt credentials from file.
 */
bool creds_load(StoredCredentials *creds)
{
    char filepath[MAX_PATH];
    DATA_BLOB input, output;
    HANDLE hFile;
    DWORD read_bytes, blob_size;
    BYTE *blob = NULL;
    bool success = false;

    memset(creds, 0, sizeof(StoredCredentials));

    if (!creds_get_path(filepath, sizeof(filepath)))
        return false;

    hFile = CreateFileA(filepath, GENERIC_READ, FILE_SHARE_READ, NULL,
                        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hFile == INVALID_HANDLE_VALUE)
        return false;

    /* Read size */
    if (!ReadFile(hFile, &blob_size, sizeof(DWORD), &read_bytes, NULL) ||
        read_bytes != sizeof(DWORD) || blob_size == 0 || blob_size > 1048576) {
        CloseHandle(hFile);
        return false;
    }

    /* Read encrypted data */
    blob = (BYTE *)malloc(blob_size);
    if (!blob) {
        CloseHandle(hFile);
        return false;
    }

    if (!ReadFile(hFile, blob, blob_size, &read_bytes, NULL) || read_bytes != blob_size) {
        free(blob);
        CloseHandle(hFile);
        return false;
    }
    CloseHandle(hFile);

    /* Decrypt with DPAPI */
    input.pbData = blob;
    input.cbData = blob_size;

    if (CryptUnprotectData(&input, NULL, NULL, NULL, NULL,
                           CRYPTPROTECT_UI_FORBIDDEN, &output)) {
        if (output.cbData == sizeof(StoredCredentials)) {
            memcpy(creds, output.pbData, sizeof(StoredCredentials));
            success = true;
        }
        LocalFree(output.pbData);
    }

    free(blob);
    return success;
}
