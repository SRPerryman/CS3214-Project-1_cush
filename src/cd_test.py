#!/usr/bin/python
#
# Tests the self implemented change_directory() function.

import sys, atexit, pexpect, proc_check, signal, time, os
from testutils import *

console = setup_tests()

# Ensure that shell prints expected prompt
expect_prompt()

# Gets the directory from where the test starts and the error
# message for a failed directory change, as well as the source
# directory (which is denoted by ~ in bash, "$HOME" in python).
# expandvars() will convert the stored value in "HOME" to a str.
start_dir = os.getcwd()
err_msg = "No such file or directory"
src_dir = os.path.expandvars("$HOME")

# Start testing:

# If we send "pwd", will it give the start_dir string?
sendline("pwd")
expect(start_dir, "Test did not start in cush-3214-project-1/src")

# Will it print the message on a nonexistent directory?
sendline("cd not_a_directory")
expect(err_msg, "Where are we now?? You're lost!")

# Will it switch to the source directory (~)?
sendline("cd && pwd")
expect(src_dir, "We are not in the source directory...Try again!")

# If we switched to the source directory directly, can we switch back?
sendline("cd -")
expect(start_dir, "Failed to switch back to starting /src directory")

# Now try switching again using cd ~
sendline("cd ~ && pwd")
expect(src_dir, "Oops, not the source directory again?")

# And now using a path?
sendline("cd CS3214/p1/cs-3214-project-1/src && pwd")
expect(start_dir, "We aren't back in the /src directory!")

# And just in case, try .. as an argument (chained ../)
sendline("cd ../../../.. && pwd")
expect(src_dir, "Using .. failed!")

test_success()
