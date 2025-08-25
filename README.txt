IMPORTANT NOTICE: 
This project was created for academic purposes as part of CS3214 at Virginia Tech (Spring 2023). 
Please do not copy this code for use in your own coursework. Doing so may violate your university's academic integrity policies.


Student Information
-------------------
Kevin Chen (kchen03)
Shayne Perryman (srperryman)


How to execute the shell
------------------------
"cd" to the posix_spawn directory and run
    > make
Then, navigate back to the src directory. 
To gurarantee a clean run, run 
    > make clean
on the command line. Then run
    > make
to create the cush executable. Finally, run 
    > ./cush
in the command line to execute the shell.


Important Notes
---------------
Implementing the "cd" built-in requires the <errno.h> library as we directly
use the set errno constant value to print errors.

Additionally, implementing the "history" built-in requires the use of the 
<readline/history.h> library to access commands supported within. Do not,
however, attempt to use the !?string[?], ^string1^string2^, or !# commands,
as those are not properly implemented.

Make sure to also have access to <fcntl.h> to access O_FLAGS.

Note that there will be temporary "possibly lost" memory each time an invalid
token is attempted to be parsed into an ast_command struct. This will go away
upon calling exit.


Description of Base Functionality
---------------------------------
jobs: To implement the jobs built-in, we utilized a for-loop to iterate through
      all jobs still remaining in the jobs list. This provides a clean report
      of all current jobs since we called a function to delete all complete
      jobs before and after running this built-in, which allows this function 
      to only access currently incomplete jobs. For printing the jobs in the 
      for-loop, we utilized the provided print_job() function for every job in 
      the list to give us the output for all jobs.

      ╔═════════════════════════════════════════════════════════════╗
      ║ Note for fg, bg, kill and stop:                             ║
      ╠═════════════════════════════════════════════════════════════╣
      ║ Within each implementation, we first set an identical check ║
      ║ for a valid argument. If no argument was passed, we printed ║
      ║ the following message:                                      ║
      ║     > <built-in>: job id missing                            ║
      ║ Else, if a non-integer string was passed, the following     ║
      ║ message was printed:                                        ║
      ║     > <built-in>: usage <built-in> <job>                    ║
      ║ Finally, if a job id was given where that jid was not       ║
      ║ currently assigned, then the following message was printed: ║
      ║     > <built-in> <job-id>: No such job                      ║
      ╚═════════════════════════════════════════════════════════════╝

fg:   For our implementation of fg, we first checked the errors above and
      quit if we encountered the error. If no error was found, we retrieved
      the corresponding job from its JID value. 
      
      To properly handle the cases where we had to check if the job had a prior 
      saved terminal state, we added a boolean value to the job struct and used 
      it to check whether to pass NULL or the saved_tty_state termios struct to 
      the command termstate_give_terminal_to(). 
      
      Following this, we sent the SIGCONT signal to the job via its PGID (via 
      killpg()), set the job's status to FOREGROUND, and called wait_for_job() 
      on the job to catch any signals passed from the job. 
      
      To handle the case where we needed to save the terminal state, we called
      termstate_sample() after to get the "last known good state" of the terminal
      before passing ownership of the terminal back to the shell.


bg:   For our implementation of bg, we again checked the errors above and 
      quit if we encountered the error. If no error was found, we retrieved 
      the corresponding job from its JID value.

      The bg command was much easier to handle as it only involves sending a
      SIGCONT signal to the job via its PGID and the killpg() function. We can 
      then set the job's status to BACKGROUND and complete the built-in function.


kill: For our implementation of kill, the same set of errors are checked before
      moving on if no errors are found. In this function, we simply send the
      signal SIGKILL to the job via its PGID and the killpg() function so that
      when handle_child_status() retrieves the signals, it will kill each child
      process successively and the call to delete all jobs will delete this job.


stop: For our implementation of stop, the set of errors listed above are checked
      before moving along if it passed all of the checks. Once it passes the
      checks, we send the SIGSTOP signal to the job via its PGID and the killpg()
      function, which will stop the job. 

      After stopping the job, we check to see if it had terminal control and save
      its terminal state if it did. Finally, we set the job's status to STOPPED 
      and exit the function.


\^C:  We let handle_child_status() handle the SIGINT signal delivered by \^C 
      by printing "^C" to the terminal and decrementing the number of jobs alive
      in the process. If the shell owns the terminal, we simply let it kill the 
      customizable shell program.


\^Z:  We let handle_child_status() handle the SIGTSTP signal delivered by \^Z
      by setting the job's status to STOPPED and saving its terminal state. 
      We send the SIGTSTP signal to the job via the job's PGID and the killpg()
      function, then print the modified version of the job's status using a
      modified version of the print_job() function.


Description of Extended Functionality
-------------------------------------
I/O:  For I/O handing, we checked the first child to see if it had to change its
      stdin to the input file. If it was the only child, we also checked if it had
      to redirect its stdout to the output file as well as if we had to send its
      stderr to the file as well. To do this, we first close the file descriptors
      before reopening them and redirecting them to the files.

      For all subsequent commands, we only checked if it was the last command in 
      the pipe. If it was, we check if we have to redirect stdout to the file and
      possibly stderr to it as well.

      For all cases, we destroyed the posix_spawn_file_actions_t object using 
      posix_spawn_file_actions_destroy() before redeclaring and initializing it
      in the following iteration.


Pipe: For piping, we checked the number of commands in the pipeline and pipe2()'d
      (n - 1) int[2] arrays with the O_CLOEXEC flag. For the first 1 to n-1 commands,
      we closed the stdout fd before reopening and redirecting it to the write end of
      the pipe. For the 2nd to n commands, we closed the stdin fd before reopening it
      to the (n-1)th pipe's read end.

      For each process, we posix_spawnp'd the process before destroying the 
      posix_spawnattr_t object with posix_spawnattr_destroy().

      Finally, after finishing all of the piping, we closed all of the fds in the 
      (n-1) x (2) 2-D array.


Exclusive Access:
      For controlling what process controlled the terminal, we first checked if we
      were spawning a first process or a subsequent process. If it was a first process, 
      we set the pgid to 0 before passing the flags to the posix_spawnattr_t object.
      Otherwise, we pass the pgid of the job (nonzero after the first process) and spawn
      it to add it to the same process group as the first process. We destroyed the 
      posix_spawnattr_t object after each command before redeclaring and initializing it
      in the subsequent loop.

      To check if we give the terminal to the job, we check that it is a foreground job.
      If it is, we wait for the job and clear any finished jobs after wait_for_job() 
      returns before returning terminal control to the shell. Otherwise, we simply print
      the background job via its JID and PGID and keep the terminal under the shell's control.

List of Additional Builtins Implemented
---------------------------------------
cd:   For this built-in, we continuously maintain a "last accessed working directory"
      buffer and take in a single argument for the implementation. This argument can
      be of the following types as a (char *):
            * NULL or ~
            * ..(/../../etc)
            * -
            * An relative or absolute path
      The implementation mainly relies on the getcwd(), getenv(), and chdir() functions,
      which get the current working directory (for storing the last accessed directory),
      get the "HOME" environment (~), and change the path respectively. If a user inputs
      an argument that chdir() cannot access, it will set an error number that we can use
      with strerror() to print the corresponding error message. Otherwise, it will change
      the directory successfully and update the last accessed directory string which will
      always be in potential use for "cd -", which switches to the last accessed directory.

history: 
      For our implementation of the history built-in, we used the <readline/history.h>
      library to support most of our arguments. We run the following checks:
            - If the user entered only a "!", then we save it and continue
            - If the user starts with an "!", check for one of four valid patterns, namely
                  * !!
                  * !n
                  * !-n 
                  * !string
              and pass it to the helper function hist_expansion() to expand into a char pointer. 
            - If user types ! within the command but not first, we do NOT support expansion.
      If the user types "history", we call the history_builtin() function to print the list
      of all commands stored in the history list regardless of what follows as unused arguments.
