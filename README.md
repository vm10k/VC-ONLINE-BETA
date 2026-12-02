# Vice City Online - BETA 

<p align="center">
  <img src="https://github.com/user-attachments/assets/b2b51df1-ef88-4f9b-9b9c-55f3f43d2300" alt="Vice City Online Logo" width="180">
</p>

<p align="center">
  <strong>A multiplayer experience for Grand Theft Auto: Vice City</strong>
  <br>
  Based on <a href="https://github.com/Parricidium/VCCoop">VCCoop</a> by Parricidium
</p>

<p align="center">
  <img src="https://github.com/user-attachments/assets/e77cd727-edfb-4044-91bf-99ca6a1fae23" alt="Vice City Online Launcher" width="90%">
</p>

---

## About

**Vice City Online** is a modified fork of [VCCoop](https://github.com/Parricidium/VCCoop), built to improve the multiplayer experience, address existing synchronization issues, increase lobby capacity, and simplify the overall client.

This fork retains the core cooperative multiplayer concept while introducing several fixes, optimizations, and changes focused on stability, security, and larger multiplayer sessions.

The goal is to make playing GTA Vice City together more reliable, with support for significantly larger lobbies and fewer unnecessary dependencies.

## What's Different?

### Major Improvements

- **127 Players Per Lobby** – Increased the lobby capacity to support up to 127 simultaneous players in a single session.
- **Mission Synchronization Fixes** – Fixed desynchronization issues affecting certain missions, improving consistency between players.
- **Vehicle Duplication Fix** – Fixed vehicle duplication occurring after players respawn at hospitals or police departments (PD).
- **Improved Save Sharing Security** – Refined the save-file sharing process, with additional attention to validation and safer handling of shared save data.
- **Network Improvements** – Various multiplayer and synchronization improvements for a more stable experience.

### Removed Features

This fork intentionally removes several features and components that are unnecessary for its multiplayer-focused direction:

- Removed shared mod distribution and mod-sharing functionality.
- Removed the DirectX 9 rendering implementation.
- Removed ray tracing functionality.
- Removed `.asi` plugin loading support.
- Removed additional rendering and mod-related components.

These changes help keep the client focused on multiplayer functionality while reducing unnecessary components and potential compatibility issues.

## Security

Security is an important part of this fork, particularly when handling files transferred between players.

The save-sharing implementation has been refined to improve how save data is transferred and handled.

The project aims to minimize unnecessary file transfers and reduce potential risks associated with sharing files between connected players.

**Important:** Only play with people you trust, and use legitimate game files. Security improvements do not constitute a guarantee that all externally supplied files are safe.

## Multiplayer

The project is designed around cooperative multiplayer in GTA Vice City.

Key capabilities include:

- Hosting and joining multiplayer lobbies.
- Cooperative story missions.
- Synchronized player movement and interactions.
- Shared vehicles and multiplayer gameplay.
- Player respawning.
- Shared host save-game progress.
- Support for up to 127 players per lobby.

## Hosting Your Own Server

You can host your own Vice City Online multiplayer server using the included Go server implementation (`server.go`).

### Requirements

- [Go](https://go.dev/dl/) installed on your machine.
- The project's server source code (`server.go`).
- An available network port configured in the server source.

Verify that Go is installed:

```bash
go version
```

### Option 1: Run Directly Using Go

```bash
go run server.go
```

The server will run directly in your terminal. Server output and connection logs will be displayed in real time.

Press `CTRL + C` to stop the server.

### Option 2: Build and Run

Build the server:

```bash
go build -o server server.go
```

Run it:

```bash
./server
```

This creates an executable named `server` that can be started without running `go run` every time.

### Option 3: Run in the Background (Linux / FreeBSD)

Build the server:

```bash
go build -o server server.go
```

Start it in the background:

```bash
nohup ./server > server.log 2>&1 &
```

Save the process ID:

```bash
echo $! > server.pid
```

View live server logs:

```bash
tail -f server.log
```

Press `CTRL + C` to exit the log viewer without stopping the server.

Stop the server:

```bash
kill "$(cat server.pid)"
```

Check whether the server is running:

```bash
ps aux | grep '[s]erver'
```

### Network Configuration

To allow other players to connect to your server:

1. Make sure the server is listening on the correct network interface and port.
2. Allow the server's configured port through your operating system firewall.
3. If hosting behind a router, configure port forwarding for the server's listening port.
4. Share your public IP address and the appropriate port with players.

Make sure your hosting provider allows incoming connections on the configured port.

**Note:** Running the server in the background with `nohup` does not automatically restart it if the process crashes or the machine reboots. For automatic restarts, consider using a process manager such as `systemd`.

---

## Requirements

- A legitimate copy of Grand Theft Auto: Vice City.
- Compatible GTA Vice City executable.
- Windows PC.

Refer to the original project's documentation for inherited installation and compatibility requirements.

## Credits & Acknowledgements

This project is a fork of:

**[Parricidium/VCCoop](https://github.com/Parricidium/VCCoop)**

Special thanks to the original author for creating the foundation of the cooperative multiplayer modification.

This fork builds upon that work with additional fixes, modifications, and improvements.

All original contributors retain credit for their respective work.

## Disclaimer

This is an unofficial, non-commercial community project.

Not affiliated with, endorsed by, or associated with Rockstar Games or Take-Two Interactive.

Grand Theft Auto and Vice City are trademarks of their respective owners.

A legally owned copy of Grand Theft Auto: Vice City is required.

---

<p align="center">
  **Developed and maintained by VM10K**
  <br>
  *Bringing Vice City Multiplayer to a bigger scale.*
</p>
