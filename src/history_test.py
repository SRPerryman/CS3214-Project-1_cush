#!/usr/bin/python
#
# Tests the self implemented history built in functions.

import sys, atexit, pexpect, proc_check, signal, time, os
from testutils import *

console = setup_tests()

# Ensure that shell prints expected prompt
expect_prompt()

# Sends the history command and checks output.
sendline("history")
expect("     1  history", "First call to history failed")

# Checks what happens upon looking for an invalid designator
sendline("!3")
expect("!3: event not found\r\n!3: No such file or directory", "It found something it shouldn't have!")

# Now try calling some other job
sendline("echo hello")
expect("hello", "Jobs are failing!")

# Try the !! expansion
sendline("!!")
expect("hello", "!! didn't work!")

# Try calling history again
sendline("history")
expect("     1  history\r\n     2  echo hello\r\n     3  echo hello\r\n     4  history", "History failed to list all valid entries!")

# Try using the !n designator
sendline("!2")
expect("hello", "Didn't call event 2: echo hello")

# Try using the !-n designator
sendline("!-1")
expect("hello", "Didn't call event 5: echo hello")

# Try using the ![string] designator
sendline("!his")
expect("     1  history\r\n     2  echo hello\r\n     3  echo hello\r\n     4  history\r\n     5  echo hello\r\n     6  echo hello\r\n     7  history", "!string event designator failed!")

# Try using just !
sendline("!")
expect("!: No such file or directory", "Unknown behavior just happened.")

# Final check on history
sendline("history")
expect("     1  history\r\n     2  echo hello\r\n     3  echo hello\r\n     4  history\r\n     5  echo hello\r\n     6  echo hello\r\n     7  history\r\n     8  !\r\n     9  history", "History didn't work properly")

# Using arrow keys
# console.send(b"^[[A"b"^[[A"b"^[[A"b"^[[A"b"^[[A"b"^[[A"b"^[[B"b"\n")
# expect("hello", "Arrow or Enter didn't send")

test_success()