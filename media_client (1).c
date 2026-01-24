// media_client.c - stays connected, can play multiple files, "exit" to quit
// Uses FFmpeg (ffplay) for playback - optimized for low-latency streaming

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <sys/time.h>
#include <sys/select.h>
#include <termios.h>
#include <errno.h>
#include <strings.h>
#include <fcntl.h>

// F_SETPIPE_SZ is Linux-specific, define it if not available
#ifndef F_SETPIPE_SZ
#define F_SETPIPE_SZ 1031
#endif

#define PORT 9000
#define BUF_SIZE 65536  // 64KB for better video throughput

#define CACHE_STREAM_LOCALLY 1

static ssize_t recv_line(int fd, char *buf, size_t cap) {
    size_t i = 0;
    while (i + 1 < cap) {
        char c;
        ssize_t n = recv(fd, &c, 1, 0);
        if (n < 0) {
            perror("recv");
            return -1;
        }
        if (n == 0) {
            if (i == 0) return 0;
            break;
        }
        buf[i++] = c;
        if (c == '\n') break;
    }
    buf[i] = '\0';
    return (ssize_t)i;
}

static void restore_terminal(const struct termios *saved, int active) {
    if (active) {
        tcsetattr(STDIN_FILENO, TCSANOW, saved);
    }
}

static int enable_raw_terminal(struct termios *saved) {
    if (!isatty(STDIN_FILENO)) {
        return 0;
    }
    if (tcgetattr(STDIN_FILENO, saved) != 0) {
        return 0;
    }
    struct termios raw = *saved;
    raw.c_lflag &= ~(ICANON | ECHO);
    raw.c_cc[VMIN] = 0;
    raw.c_cc[VTIME] = 0;
    if (tcsetattr(STDIN_FILENO, TCSANOW, &raw) != 0) {
        return 0;
    }
    return 1;
}

// Helper to re-apply raw terminal mode if it gets disturbed (used by mpv video path)
static void ensure_raw_terminal(const struct termios *saved) {
    if (!saved) return;
    if (!isatty(STDIN_FILENO)) return;

    struct termios raw = *saved;
    raw.c_lflag &= ~(ICANON | ECHO);
    raw.c_cc[VMIN] = 0;
    raw.c_cc[VTIME] = 0;
    tcsetattr(STDIN_FILENO, TCSANOW, &raw);
}

static pid_t launch_ffplay_from_pipe(const char *title_hint, int read_fd) {
    pid_t pid = fork();
    if (pid < 0) {
        perror("fork");
        close(read_fd);
        return -1;
    }
    if (pid == 0) {
        if (dup2(read_fd, STDIN_FILENO) < 0) {
            perror("dup2");
            _exit(EXIT_FAILURE);
        }
        close(read_fd);
        // FFmpeg ffplay with low-latency options for audio streaming
        // Start with basic working arguments, then add optimizations
        execlp("ffplay", "ffplay",
               "-nodisp",           // No display window (audio only)
               "-autoexit",         // Exit when done
               "-loglevel", "warning", // Show warnings to debug
               "-fflags", "nobuffer", // No buffering
               "-", (char *)NULL);
        perror("execlp");
        _exit(EXIT_FAILURE);
    }
    close(read_fd);
    return pid;
}

static void wait_for_player_completion(pid_t player_pid) {
    if (player_pid <= 0) {
        return;
    }

    int status = 0;
    while (waitpid(player_pid, &status, 0) < 0) {
        if (errno == EINTR) {
            continue;
        }
        perror("waitpid");
        return;
    }

    if (WIFEXITED(status)) {
        printf("Playback finished (exit code %d).\n", WEXITSTATUS(status));
    } else if (WIFSIGNALED(status)) {
        printf("Playback stopped (signal %d).\n", WTERMSIG(status));
    }
}

static int is_video_file(const char *filename) {
    if (!filename) return 0;
    const char *dot = strrchr(filename, '.');
    if (!dot) return 0;
    dot++;
    if (strcasecmp(dot, "mp4") == 0 || strcasecmp(dot, "mkv") == 0 ||
        strcasecmp(dot, "mov") == 0 || strcasecmp(dot, "avi") == 0 ||
        strcasecmp(dot, "webm") == 0 || strcasecmp(dot, "flv") == 0) {
        return 1;
    }
    return 0;
}

static pid_t launch_ffplay_for_video(const char *fifo_path, int read_fd) {
    pid_t pid = fork();
    if (pid < 0) {
        perror("fork");
        close(read_fd);
        return -1;
    }
    if (pid == 0) {
        if (dup2(read_fd, STDIN_FILENO) < 0) {
            perror("dup2");
            _exit(EXIT_FAILURE);
        }
        close(read_fd);
        // FFmpeg ffplay with optimized low-latency settings for video streaming
        // Add format hints to help codec detection
        const char *format = "mp4";  // Default, will auto-detect if wrong
        if (fifo_path) {
            const char *ext = strrchr(fifo_path, '.');
            if (ext && strcasecmp(ext, ".mkv") == 0) format = "matroska";
            else if (ext && strcasecmp(ext, ".avi") == 0) format = "avi";
            else if (ext && strcasecmp(ext, ".mov") == 0) format = "mov";
        }
        execlp("ffplay", "ffplay",
               "-autoexit",         // Exit when done
               "-loglevel", "warning", // Show warnings to debug
               "-f", format,        // Force format (helps codec detection)
               "-fflags", "nobuffer", // No buffering
               "-framedrop",        // Drop frames if behind
               "-", (char *)NULL);
        perror("execlp");
        _exit(EXIT_FAILURE);
    }
    close(read_fd);
    return pid;
}

// mpv-based launcher for video playback (used only for video, audio stays on ffplay)
static pid_t launch_mpv_for_video(const char *fifo_path, int read_fd) {
    pid_t pid = fork();
    if (pid < 0) {
        perror("fork");
        close(read_fd);
        return -1;
    }
    if (pid == 0) {
        if (dup2(read_fd, STDIN_FILENO) < 0) {
            perror("dup2");
            _exit(EXIT_FAILURE);
        }
        close(read_fd);
        // mpv with ultra-low-latency video settings; terminal input disabled
        execlp("mpv", "mpv",
               "--no-input-terminal",           // Let client handle keyboard
               "--cache=no",                    // No caching (lowest latency)
               "--demuxer-lavf-o=fflags=+nobuffer", // No buffering
               "--framedrop=decoder",           // Drop frames if behind
               "--audio-buffer=0.1",            // Small audio buffer (100ms)
               "--vd-lavc-threads=1",           // Single thread (lower latency)
               "--quiet",                       // Quiet mode
               "--really-quiet",                // Really quiet
               "-", (char *)NULL);
        perror("execlp");
        _exit(EXIT_FAILURE);
    }
    close(read_fd);
    return pid;
}

static int stream_or_download_media(int sockfd, long long size, const char *title_hint) {
    int is_video = is_video_file(title_hint);
    
    FILE *fp = NULL;
    if (title_hint && *title_hint) {
        fp = fopen(title_hint, "wb");
        if (!fp) {
            perror("fopen");
            return -1;
        }
    } else {
        fprintf(stderr, "Error: No filename provided.\n");
        return -1;
    }

    int pipefd[2];
    int pipe_write_fd = -1;
    pid_t player_pid = -1;
    int streaming_enabled = 0;

    // Use pipe for both audio and video - works much better than file streaming
    if (pipe(pipefd) == 0) {
        // Increase pipe buffer size for better video streaming (especially important for video)
        // Default is usually 64KB, we'll try to increase it to 2MB for video
        int pipe_size = is_video ? (2 * 1024 * 1024) : (512 * 1024);  // 2MB for video, 512KB for audio
        if (fcntl(pipefd[0], F_SETPIPE_SZ, pipe_size) < 0) {
            // If setting fails, that's okay - use default
        }
        if (fcntl(pipefd[1], F_SETPIPE_SZ, pipe_size) < 0) {
            // If setting fails, that's okay - use default
        }
        
        // Keep blocking writes - ensures all data gets through
        // Non-blocking can cause data loss which leads to early termination
        
        pipe_write_fd = pipefd[1];
        if (is_video) {
            // For video: Use FFmpeg with low-latency settings
            player_pid = launch_ffplay_for_video(title_hint, pipefd[0]);
            if (player_pid > 0) {
                streaming_enabled = 1;
                printf("Streaming video via FFmpeg (low-latency mode)...\n");
            } else {
                close(pipefd[1]);
                pipe_write_fd = -1;
            }
        } else {
            // For audio: Use FFmpeg with low-latency settings
            player_pid = launch_ffplay_from_pipe(title_hint, pipefd[0]);
            if (player_pid > 0) {
                streaming_enabled = 1;
                printf("Streaming audio via FFmpeg (low-latency mode)...\n");
            } else {
                close(pipefd[1]);
                pipe_write_fd = -1;
            }
        }
    } else {
        perror("pipe");
        streaming_enabled = 0;
    }

    long long remaining = size;
    char buffer[BUF_SIZE];

    // If streaming failed and it's not a video, just download
    if (!streaming_enabled && !is_video) {
        printf("Streaming unavailable. Downloading...\n");
        while (remaining > 0) {
            size_t chunk = (remaining < BUF_SIZE) ? (size_t)remaining : BUF_SIZE;
            ssize_t r = recv(sockfd, buffer, chunk, 0);
            if (r <= 0) {
                if (r < 0) perror("recv");
                else printf("Server closed connection unexpectedly.\n");
                fclose(fp);
                return -1;
            }
            fwrite(buffer, 1, (size_t)r, fp);
            remaining -= r;
        }
        fclose(fp);
        printf("Download complete. Saved as '%s'.\n", title_hint);
        return 0;
    }

    struct termios old_term;
    memset(&old_term, 0, sizeof(old_term));
    int term_modified = enable_raw_terminal(&old_term);
    if (term_modified) {
        printf("Press 's' anytime to stop playback early.\n");
        fflush(stdout);
    }

    int playback_active = 1;
    int abort_sent = 0;

    while (remaining > 0 && playback_active) {
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(sockfd, &rfds);
        int maxfd = sockfd;

        if (term_modified) {
            FD_SET(STDIN_FILENO, &rfds);
            if (STDIN_FILENO > maxfd) {
                maxfd = STDIN_FILENO;
            }
        }

        struct timeval tv = {0, 200000};
        int ready = select(maxfd + 1, &rfds, NULL, NULL, &tv);
        if (ready < 0) {
            if (errno == EINTR) {
                continue;
            }
            perror("select");
            break;
        }

        if (term_modified && FD_ISSET(STDIN_FILENO, &rfds)) {
            char ch;
            ssize_t r = read(STDIN_FILENO, &ch, 1);
            if (r > 0 && (ch == 's' || ch == 'S')) {
                if (playback_active && !abort_sent) {
                    printf("\nStopping playback and requesting server to stop streaming...\n");
                    fflush(stdout);
                    playback_active = 0;
                    abort_sent = 1;
                    
                    // Close pipe first to stop data flow
                    if (pipe_write_fd >= 0) {
                        close(pipe_write_fd);
                        pipe_write_fd = -1;
                    }
                    
                    // Send abort command to server
                    if (send(sockfd, "ABORT\n", 6, 0) < 0) {
                        perror("send abort");
                    }
                    
                    // Forcefully terminate ffplay
                    if (player_pid > 0) {
                        // Try SIGTERM first (gentle)
                        if (kill(player_pid, SIGTERM) != 0 && errno != ESRCH) {
                            perror("kill SIGTERM");
                        } else {
                            // Wait a bit to see if it exits
                            usleep(100000);  // 100ms
                            // Check if still running, if so use SIGKILL (forceful)
                            if (kill(player_pid, 0) == 0) {
                                // Process still exists, force kill
                                if (kill(player_pid, SIGKILL) != 0 && errno != ESRCH) {
                                    perror("kill SIGKILL");
                                }
                            }
                        }
                    }
                    break;  // Exit streaming loop
                }
            }
        }

        if (!FD_ISSET(sockfd, &rfds)) {
            continue;
        }

        size_t chunk = (remaining < BUF_SIZE) ? (size_t)remaining : BUF_SIZE;
        ssize_t r = recv(sockfd, buffer, chunk, 0);
        if (r < 0) {
            perror("recv");
            break;
        }
        if (r == 0) {
            printf("Server closed connection unexpectedly during stream.\n");
            break;
        }

        remaining -= r;

        // Always write to file for caching
        if (fp) {
            size_t written = fwrite(buffer, 1, (size_t)r, fp);
            if (written < (size_t)r && ferror(fp)) {
                perror("fwrite");
                fclose(fp);
                fp = NULL;
            }
        }

        // Write to pipe for streaming (both audio and video)
        // Blocking writes ensure all data gets through - pipe buffer handles flow control
        if (pipe_write_fd >= 0) {
            ssize_t sent = 0;
            while (sent < r) {
                ssize_t w = write(pipe_write_fd, buffer + sent, (size_t)(r - sent));
                if (w < 0) {
                    if (errno == EINTR) {
                        continue;  // Interrupted by signal, try again
                    }
                    if (errno == EPIPE) {
                        // FFmpeg closed the pipe (probably exited or crashed)
                        printf("FFmpeg closed the pipe - playback may have ended.\n");
                        close(pipe_write_fd);
                        pipe_write_fd = -1;
                        break;
                    }
                    perror("write to pipe");
                    close(pipe_write_fd);
                    pipe_write_fd = -1;
                    break;
                }
                if (w == 0) {
                    // Shouldn't happen with blocking write, but handle it
                    break;
                }
                sent += w;
            }
        }
    }

    if (pipe_write_fd >= 0) {
        close(pipe_write_fd);
    }
    if (fp) {
        fclose(fp);
    }

    restore_terminal(&old_term, term_modified);
    
    if (abort_sent) {
        printf("Stream aborted by user. Returning to menu.\n");
        // Don't wait for FFmpeg - it's already been killed
        return 0;
    }
    
    wait_for_player_completion(player_pid);

    if (remaining == 0) {
        printf("Stream completed successfully.\n");
        return 0;
    }
    return -1;
}

// New video-only streaming path using mpv logic; audio continues to use ffplay path above.
static int stream_or_download_media_video_mpv(int sockfd, long long size, const char *title_hint) {
    int is_video = is_video_file(title_hint);
    if (!is_video) {
        // Should not be called for non-video; fall back defensively
        return stream_or_download_media(sockfd, size, title_hint);
    }

    FILE *fp = NULL;
    if (title_hint && *title_hint) {
        fp = fopen(title_hint, "wb");
        if (!fp) {
            perror("fopen");
            return -1;
        }
    } else {
        fprintf(stderr, "Error: No filename provided.\n");
        return -1;
    }

    int pipefd[2];
    int pipe_write_fd = -1;
    pid_t player_pid = -1;
    int streaming_enabled = 0;

    // Pipe-based streaming into mpv
    if (pipe(pipefd) == 0) {
        int pipe_size = 2 * 1024 * 1024;  // 2MB for video
        if (fcntl(pipefd[0], F_SETPIPE_SZ, pipe_size) < 0) {
            // Ignore failure, use default
        }
        if (fcntl(pipefd[1], F_SETPIPE_SZ, pipe_size) < 0) {
            // Ignore failure, use default
        }

        pipe_write_fd = pipefd[1];

        player_pid = launch_mpv_for_video(title_hint, pipefd[0]);
        if (player_pid > 0) {
            streaming_enabled = 1;
            printf("Streaming video via mpv/SDL (ultra-low-latency mode)...\n");
        } else {
            close(pipefd[1]);
            pipe_write_fd = -1;
        }
    } else {
        perror("pipe");
        streaming_enabled = 0;
    }

    long long remaining = size;
    char buffer[BUF_SIZE];

    // If streaming failed, just download the video
    if (!streaming_enabled) {
        printf("Streaming unavailable. Downloading video...\n");
        while (remaining > 0) {
            size_t chunk = (remaining < BUF_SIZE) ? (size_t)remaining : BUF_SIZE;
            ssize_t r = recv(sockfd, buffer, chunk, 0);
            if (r <= 0) {
                if (r < 0) perror("recv");
                else printf("Server closed connection unexpectedly.\n");
                fclose(fp);
                return -1;
            }
            fwrite(buffer, 1, (size_t)r, fp);
            remaining -= r;
        }
        fclose(fp);
        printf("Download complete. Saved as '%s'.\n", title_hint);
        return 0;
    }

    struct termios old_term;
    memset(&old_term, 0, sizeof(old_term));
    int term_modified = enable_raw_terminal(&old_term);

    // Try to open /dev/tty for input so mpv can't steal it
    int tty_fd = -1;
    if (term_modified) {
        tty_fd = open("/dev/tty", O_RDONLY | O_NONBLOCK);
        if (tty_fd < 0) {
            // Fallback to STDIN if /dev/tty fails
            tty_fd = STDIN_FILENO;
            int flags = fcntl(tty_fd, F_GETFL);
            if (flags >= 0) {
                fcntl(tty_fd, F_SETFL, flags | O_NONBLOCK);
            }
        }
        printf("Controls: SPACE = pause/unpause | E = exit streaming and return to menu\n");
        fflush(stdout);
    }

    int playback_active = 1;
    int abort_sent = 0;
    int input_check_counter = 0;
    int paused = 0;

    while (remaining > 0 && playback_active) {
        // Periodically ensure terminal stays in raw mode
        if (term_modified && (input_check_counter % 10 == 0)) {
            ensure_raw_terminal(&old_term);
        }
        input_check_counter++;

        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(sockfd, &rfds);
        int maxfd = sockfd;

        if (term_modified && tty_fd >= 0) {
            FD_SET(tty_fd, &rfds);
            if (tty_fd > maxfd) {
                maxfd = tty_fd;
            }
        }

        struct timeval tv = {0, 20000}; // 20ms
        int ready = select(maxfd + 1, &rfds, NULL, NULL, &tv);
        if (ready < 0) {
            if (errno == EINTR) {
                continue;
            }
            perror("select");
            break;
        }

        // Detect if mpv window was closed directly
        if (player_pid > 0 && playback_active && !abort_sent) {
            if (kill(player_pid, 0) != 0) {
                if (errno == ESRCH) {
                    printf("\nPlayer window was closed. Stopping streaming and returning to menu...\n");
                    fflush(stdout);
                    playback_active = 0;
                    abort_sent = 1;

                    if (pipe_write_fd >= 0) {
                        close(pipe_write_fd);
                        pipe_write_fd = -1;
                    }

                    if (send(sockfd, "ABORT\n", 6, 0) < 0) {
                        perror("send abort");
                    }

                    break;
                }
            }
        }

        // Keyboard controls
        if (term_modified && tty_fd >= 0 && FD_ISSET(tty_fd, &rfds)) {
            ensure_raw_terminal(&old_term);

            while (1) {
                char ch;
                ssize_t r = read(tty_fd, &ch, 1);
                if (r <= 0) {
                    if (r < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
                        perror("read from terminal");
                    }
                    break;
                }

                if (ch == ' ') {
                    if (player_pid > 0 && !abort_sent) {
                        int sig = paused ? SIGCONT : SIGSTOP;
                        if (kill(player_pid, sig) != 0) {
                            if (errno != ESRCH) {
                                perror(paused ? "kill SIGCONT (resume)" : "kill SIGSTOP (pause)");
                            }
                        } else {
                            paused = !paused;
                        }
                    }
                    ensure_raw_terminal(&old_term);
                    continue;
                } else if (ch == 'e' || ch == 'E') {
                    if (playback_active && !abort_sent) {
                        printf("\nStopping streaming and returning to menu...\n");
                        fflush(stdout);
                        playback_active = 0;
                        abort_sent = 1;

                        if (pipe_write_fd >= 0) {
                            close(pipe_write_fd);
                            pipe_write_fd = -1;
                        }

                        if (send(sockfd, "ABORT\n", 6, 0) < 0) {
                            perror("send abort");
                        }

                        if (player_pid > 0) {
                            if (kill(player_pid, SIGTERM) != 0 && errno != ESRCH) {
                                perror("kill SIGTERM");
                            } else {
                                usleep(100000); // 100ms
                                if (kill(player_pid, 0) == 0) {
                                    if (kill(player_pid, SIGKILL) != 0 && errno != ESRCH) {
                                        perror("kill SIGKILL");
                                    }
                                }
                            }
                        }
                        break;
                    }
                    break;
                }
            }
        }

        if (!FD_ISSET(sockfd, &rfds)) {
            continue;
        }

        size_t chunk = (remaining < BUF_SIZE) ? (size_t)remaining : BUF_SIZE;
        ssize_t r = recv(sockfd, buffer, chunk, 0);
        if (r < 0) {
            perror("recv");
            break;
        }
        if (r == 0) {
            printf("Server closed connection unexpectedly during stream.\n");
            break;
        }

        remaining -= r;

        if (fp) {
            size_t written = fwrite(buffer, 1, (size_t)r, fp);
            if (written < (size_t)r && ferror(fp)) {
                perror("fwrite");
                fclose(fp);
                fp = NULL;
            }
        }

        if (pipe_write_fd >= 0 && !paused) {
            ssize_t sent = 0;
            while (sent < r) {
                ssize_t w = write(pipe_write_fd, buffer + sent, (size_t)(r - sent));
                if (w < 0) {
                    if (errno == EINTR) {
                        continue;
                    }
                    if (errno == EPIPE) {
                        if (playback_active && !abort_sent) {
                            printf("\nPlayer closed. Stopping streaming and returning to menu...\n");
                            fflush(stdout);
                            playback_active = 0;
                            abort_sent = 1;

                            close(pipe_write_fd);
                            pipe_write_fd = -1;

                            if (send(sockfd, "ABORT\n", 6, 0) < 0) {
                                perror("send abort");
                            }

                            break;
                        } else {
                            close(pipe_write_fd);
                            pipe_write_fd = -1;
                            break;
                        }
                    }
                    perror("write to pipe");
                    close(pipe_write_fd);
                    pipe_write_fd = -1;
                    break;
                }
                if (w == 0) {
                    break;
                }
                sent += w;
            }
        }
    }

    if (pipe_write_fd >= 0) {
        close(pipe_write_fd);
    }
    if (fp) {
        fclose(fp);
    }

    if (term_modified && tty_fd >= 0 && tty_fd != STDIN_FILENO) {
        close(tty_fd);
    }

    restore_terminal(&old_term, term_modified);

    if (abort_sent) {
        // Stream was stopped by user or window close; client stays connected
        return 0;
    }

    wait_for_player_completion(player_pid);

    if (remaining == 0) {
        printf("Stream completed successfully.\n");
        return 0;
    }
    return -1;
}

static int display_menu(int sockfd, const char *prefill) {
    char buffer[BUF_SIZE];

    if (prefill) {
        printf("%s", prefill);
        if (strcmp(prefill, "END\n") == 0) {
            return 0;
        }
    }

    while (1) {
        ssize_t n = recv_line(sockfd, buffer, sizeof(buffer));
        if (n < 0) {
            printf("Error receiving menu.\n");
            return -1;
        }
        if (n == 0) {
            printf("Server closed connection.\n");
            return -1;
        }
        printf("%s", buffer);
        if (strcmp(buffer, "END\n") == 0) {
            break;
        }
    }
    return 0;
}

int main(int argc, char *argv[]) {
    int sockfd;
    struct sockaddr_in server_addr;
    char buffer[BUF_SIZE];
    int menu_cached = 0;

#ifdef SIGPIPE
    signal(SIGPIPE, SIG_IGN);
#endif

    if (argc != 2) {
        fprintf(stderr, "Usage: %s <server_ip>\n", argv[0]);
        fprintf(stderr, "Example: %s 192.168.10.10\n", argv[0]);
        exit(EXIT_FAILURE);
    }

    const char *server_ip = argv[1];

    sockfd = socket(AF_INET, SOCK_STREAM, 0);
    if (sockfd < 0) {
        perror("socket");
        exit(EXIT_FAILURE);
    }

    memset(&server_addr, 0, sizeof(server_addr));
    server_addr.sin_family = AF_INET;
    server_addr.sin_port = htons(PORT);
    if (inet_pton(AF_INET, server_ip, &server_addr.sin_addr) <= 0) {
        perror("inet_pton");
        close(sockfd);
        exit(EXIT_FAILURE);
    }

    if (connect(sockfd, (struct sockaddr *)&server_addr, sizeof(server_addr)) < 0) {
        perror("connect");
        close(sockfd);
        exit(EXIT_FAILURE);
    }

    printf("Connected to server %s:%d\n", server_ip, PORT);

    while (1) {
        if (!menu_cached) {
            printf("\n");
            if (display_menu(sockfd, NULL) < 0) {
                break;
            }
            printf("\n");
            menu_cached = 1;
        }

        printf("Enter selection (number, 'back', or 'exit'): ");
        fflush(stdout);

        char choice_line[64];
        if (!fgets(choice_line, sizeof(choice_line), stdin)) {
            fprintf(stderr, "Error reading input.\n");
            break;
        }
        choice_line[strcspn(choice_line, "\r\n")] = '\0';

        if (strcmp(choice_line, "exit") == 0 || strcmp(choice_line, "EXIT") == 0 ||
            strcmp(choice_line, "0") == 0) {
            char send_line[128];
            snprintf(send_line, sizeof(send_line), "%s\n", choice_line);
            send(sockfd, send_line, strlen(send_line), 0);
            printf("Exiting client.\n");
            break;
        }

        if (strcasecmp(choice_line, "back") == 0 || strcasecmp(choice_line, "b") == 0) {
            char send_line[128];
            snprintf(send_line, sizeof(send_line), "%s\n", choice_line);
            send(sockfd, send_line, strlen(send_line), 0);
            menu_cached = 0;
            continue;
        }

        char send_line[128];
        snprintf(send_line, sizeof(send_line), "%s\n", choice_line);
        if (send(sockfd, send_line, strlen(send_line), 0) < 0) {
            perror("send");
            break;
        }

        ssize_t n = recv_line(sockfd, buffer, sizeof(buffer));
        if (n <= 0) {
            if (n == 0) {
                printf("Server closed connection.\n");
            } else {
                printf("Failed to read server response.\n");
            }
            break;
        }

        if (strncmp(buffer, "SIZE ", 5) != 0) {
            if (display_menu(sockfd, buffer) < 0) {
                break;
            }
            printf("\n");
            menu_cached = 1;
            continue;
        }

        long long size = 0;
        char remote_name[256] = "stream.bin";
        int parsed = sscanf(buffer, "SIZE %lld %255s", &size, remote_name);
        if (parsed < 1 || size <= 0) {
            printf("Unexpected header from server: %s\n", buffer);
            menu_cached = 0;
            continue;
        }
        if (parsed == 1) {
            snprintf(remote_name, sizeof(remote_name), "stream_%lld.bin", size);
        }

        printf("Streaming %lld bytes as '%s'...\n", size, remote_name);
        if (is_video_file(remote_name)) {
            if (stream_or_download_media_video_mpv(sockfd, size, remote_name) < 0) {
                printf("Streaming failed. Closing client.\n");
                break;
            }
        } else {
            if (stream_or_download_media(sockfd, size, remote_name) < 0) {
                printf("Streaming failed. Closing client.\n");
                break;
            }
        }
        menu_cached = 0;
    }

    close(sockfd);

}
