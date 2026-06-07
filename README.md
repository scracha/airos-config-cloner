# AirOS Config Cloner

A Windows GUI utility for cloning configuration from one Ubiquiti AirOS radio to another.

![Screenshot](screenshots/screenshot1.jpg)

## Features

- **GUI Interface** — Native Win32 dialog-based UI with tooltips
- **Load Config from File** — Browse for a local `system.cfg` file and push it directly to the destination, skipping source SSH entirely. Useful when the source radio is dead/decommissioned but you have a config backup on disk.
- **Encrypted Credential Storage** — Uses Windows DPAPI to encrypt/decrypt stored credentials
- **Separate Source & Destination Credentials** — Configure different usernames, passwords, and ports for source and destination radios
- **Ping Check** — Validates source and destination are reachable before attempting SSH
- **SSH Config Clone** — Reads `/tmp/system.cfg` from source, writes to destination via binary-safe channel transfer, persists with `cfgmtd -w`
- **AirControl2 Fallback** — If source is unreachable, offers to pull last known config from AirControl2 backup
- **Auto-reboot** — Reboots destination after config is applied; cleanly disconnects source
- **Pre-clone Backup** — Backs up the destination's existing config as `/tmp/system.cfg.pre_clone` before overwriting

## Config Source Priority

The cloner supports three ways to obtain the source config (in order of priority):

1. **Loaded file** — If you've clicked "Load Config File..." and selected a `.cfg` file, that file is used directly. Source IP/credentials are ignored.
2. **Live SSH** — If no file is loaded, the cloner SSHs into the source radio and reads `/tmp/system.cfg`.
3. **AirControl2 fallback** — If the source radio fails the ping check, you're prompted to pull the last known config from AirControl2.

## Build Requirements

- **Compiler:** MinGW-w64 (GCC) or MSVC
- **Libraries:**
  - `libssh2` — SSH connectivity
  - `libcurl` — AirControl2 REST API
  - `crypt32.lib` — Windows DPAPI encryption
  - `ws2_32.lib` — Winsock (networking)
  - `iphlpapi.lib` — ICMP ping
  - `comctl32.lib` — Common controls (progress bar, tooltips)
  - `comdlg32.lib` — Common dialogs (Open File dialog)

## Build (CMake with vcpkg)

```cmd
cmake -B build -DCMAKE_TOOLCHAIN_FILE=C:/vcpkg/scripts/buildsystems/vcpkg.cmake
cmake --build build --config Release
```

## Build (MinGW-w64)

```bash
# Install dependencies via vcpkg or MSYS2:
pacman -S mingw-w64-x86_64-libssh2 mingw-w64-x86_64-curl

# Build:
gcc -O2 -mwindows -o airos_cloner.exe main.c gui.c ssh_ops.c credentials.c aircontrol2.c ping_check.c clone_logic.c \
    -lssh2 -lcurl -lws2_32 -liphlpapi -lcrypt32 -lcomctl32 -lcomdlg32
```

## Build (MSVC with vcpkg)

```cmd
cl /O2 /Fe:airos_cloner.exe main.c gui.c ssh_ops.c credentials.c aircontrol2.c ping_check.c clone_logic.c ^
    /link ws2_32.lib iphlpapi.lib crypt32.lib comctl32.lib comdlg32.lib libssh2.lib libcurl.lib
```

## Usage

1. Run `airos_cloner.exe`
2. Enter destination IP (required)
3. Either:
   - Enter source IP to clone live from another radio, **or**
   - Click **Load Config File...** to select a `system.cfg` from disk
4. Optionally enter username/password/port (or leave blank to use stored defaults)
5. Click **Clone Config**
6. If source is not pingable and no file is loaded, you'll be prompted to try AirControl2

### Loading Config from File

Click **Load Config File...** in the Source section to open a file browser. Select any AirOS `system.cfg` file (up to 256KB). The file is validated to contain key=value pairs.

Once loaded:
- The filename and size are shown below the button
- Source IP and credentials fields are ignored during clone
- The config is pushed directly to the destination radio

Click **Clear** next to the button to discard the loaded file and revert to live SSH mode.

## Stored Credentials

Credentials are stored encrypted in `%APPDATA%\AirOSCloner\credentials.dat` using Windows DPAPI.
Only the user who saved them can decrypt them.

Click **Save Credentials** to persist the current GUI fields. They'll be auto-loaded next time you run the app and used as defaults for any blank fields.

## SSH Details

AirOS radios require legacy SSH algorithms:
- KEX: `diffie-hellman-group1-sha1`, `diffie-hellman-group14-sha1`
- Host keys: `ssh-rsa`, `ssh-dss`
- Ciphers: `aes128-cbc`, `aes256-cbc`, `3des-cbc`

Default port: 22 (configurable per source/destination)
Default credentials: `ubnt` / `ubnt`

## Config Clone Process

### From live source (SSH)

1. Ping source and destination
2. SSH into source → `cat /tmp/system.cfg` → store in memory
3. SSH into destination → backup existing config → write new config via channel → `cfgmtd -w` → reboot
4. Disconnect from both

### From file

1. Load file into memory (already done when user clicked the button)
2. Ping destination
3. SSH into destination → backup existing config → write file content via channel → `cfgmtd -w` → reboot
4. Disconnect

### From AirControl2

1. Authenticate with AirControl2 REST API
2. Retrieve last known config for the source IP
3. Ping destination
4. SSH into destination → backup → write config via channel → `cfgmtd -w` → reboot
5. Disconnect
