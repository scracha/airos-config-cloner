#include "common.h"
#include <curl/curl.h>
#include <libssh2.h>

/**
 * AirOS Config Cloner - Main Entry Point
 *
 * Windows GUI application for cloning Ubiquiti AirOS radio configurations.
 * Requires: libssh2, libcurl, Windows DPAPI (crypt32), Winsock2, ICMP API.
 */

int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance,
                   LPSTR lpCmdLine, int nCmdShow)
{
    (void)hPrevInstance;
    (void)lpCmdLine;
    (void)nCmdShow;

    /* Initialize Winsock */
    WSADATA wsaData;
    if (WSAStartup(MAKEWORD(2, 2), &wsaData) != 0) {
        MessageBoxA(NULL, "Winsock initialization failed.", "Fatal Error", MB_OK | MB_ICONERROR);
        return 1;
    }

    /* Initialize libssh2 */
    if (libssh2_init(0) != 0) {
        MessageBoxA(NULL, "libssh2 initialization failed.", "Fatal Error", MB_OK | MB_ICONERROR);
        WSACleanup();
        return 1;
    }

    /* Initialize libcurl */
    if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) {
        MessageBoxA(NULL, "libcurl initialization failed.", "Fatal Error", MB_OK | MB_ICONERROR);
        libssh2_exit();
        WSACleanup();
        return 1;
    }

    /* Run the GUI */
    int result = gui_run(hInstance);

    /* Cleanup */
    curl_global_cleanup();
    libssh2_exit();
    WSACleanup();

    return result;
}
