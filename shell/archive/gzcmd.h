#ifndef GZCMD_H
#define GZCMD_H

// Handles the shell commands gzip, gunzip and zcat.
// Returns 1 if the command was one of ours (and already ran), 0 if it is not for us.
int gz_shell_command(const char *cmd);

#endif
