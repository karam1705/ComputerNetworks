# Multimedia Streaming over TCP (Client–Server)

A unicast multimedia streaming system implemented in C that delivers real-time audio and video over a routed TCP network using a custom application-layer protocol.

---

## 📖 Overview

This project implements a **complete multimedia streaming system** built on top of **TCP**, developed as part of a **Computer Networks** course.

Unlike basic file transfer applications, this system was designed to emulate **real streaming behavior**, including persistent connections, continuous data delivery, real-time playback, and concurrent client support.

The system follows a classic **client–server architecture**:
- The server streams multimedia content to connected clients
- Clients receive the stream and send playback control commands (play, pause, stop, etc.)
- Each client connection is handled independently, allowing multiple clients to stream concurrently

---

## 🎯 Project Objectives

The main objectives of this project were to:

- Design and implement a **custom application-layer streaming protocol**
- Stream multimedia data continuously over TCP
- Support **multiple concurrent clients**
- Deploy and test the system across **routed network topologies**
- Validate correct operation using routing and packet-level analysis

---

## 🌐 Networking Concepts Demonstrated

This project demonstrates several core **Computer Networks** concepts:

- TCP socket programming (`socket`, `bind`, `listen`, `accept`, `connect`)
- Reliable stream-based communication
- Client–server communication model
- Custom application-layer protocol design
- Concurrent server implementation using POSIX threads
- Streaming over routed networks with multiple subnets
- Full-duplex communication (media + control)
- Graceful connection setup and teardown

---

## 🧠 System Architecture

```text
+-------------+        Routed TCP Network        +-------------+
|   Client    | <-----------------------------> |   Server    |
| (Playback)  |   Control + Media Byte Stream   | (Streaming) |
+-------------+                                  +-------------+
        |                                               |
        |                                               |
+-------------+                                  +-------------+
|   Client    | <-----------------------------> |   Thread    |
+-------------+                                  +-------------+

## 🌐 Networking Concepts Demonstrated

This project demonstrates several core **Computer Networks** concepts:

- TCP socket programming (`socket`, `bind`, `listen`, `accept`, `connect`)
- Reliable stream-based communication
- Client–server communication model
- Custom application-layer protocol design
- Concurrent server implementation using POSIX threads
- Streaming over routed networks with multiple subnets
- Full-duplex communication (media + control)
- Graceful connection setup and teardown

---

## 🖥️ Server Design

The server application runs as a **multithreaded TCP server** and acts as the media source.

### Server Responsibilities

- Listens for incoming TCP connections
- Spawns a dedicated thread for each connected client
- Exposes a structured **media catalog**
- Maintains a persistent control loop per client
- Streams requested media in **timed chunks** to emulate real streaming
- Prevents receiver overruns by pacing transmission
- Handles client disconnects cleanly

The server sends:
1. A text-based media menu  
2. A custom protocol header  
3. A continuous stream of raw audio or video bytes  

---

## 💻 Client Design

The client application maintains an **interactive session** with the server and handles playback.

### Client Responsibilities

- Connects to the server via TCP
- Parses the server’s media menu
- Sends numeric control commands
- Receives continuous media byte streams
- Performs real-time playback:
  - **Video** using SDL
  - **Audio** using FFmpeg
- Maintains synchronization while streaming
- Terminates the session cleanly on exit

---

## 📡 Application-Layer Protocol

Because TCP provides only a byte stream, this project implements a **minimal custom application-layer protocol**.

### Protocol Characteristics

- Text-based menu for transparency and debugging
- Simple numeric client commands
- Custom media header preceding each stream
- Continuous raw byte streaming for media data

### Design Rationale

- Keeps protocol behavior easy to inspect in packet captures
- Makes streaming logic transparent at the network level
- Separates **control** and **data** clearly

---

## 🧪 Network Deployment & Validation

The system was deployed and tested in a **routed network environment** featuring:

- Two routers
- Multiple subnets
- Static IP addressing
- Linux hosts acting as server and clients

Validation included:
- End-to-end connectivity verification
- Routing table inspection
- Live packet analysis using network sniffing tools
- Verification of continuous streaming behavior across routers

---

## 📦 Repository Contents

- `media_server.c` — Multithreaded TCP server and streaming logic  
- `media_client.c` — TCP client with media reception and playback  

