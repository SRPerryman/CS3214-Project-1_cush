Student Information
-------------------
Kevin Chen (kchen03)
Shayne Perryman (srperryman)


How to execute the shell
------------------------
Navigate into the ./src file directory.
Then run "./cush" in the command line.


Important Notes
---------------
<Any important notes about your system>
For our built in history function and cd function we do make use of several other includes not normally in the starter code.
Those were:
            #include <fcntl.h>
            #include <errno.h>
            #include <readline/history.h>


Description of Base Functionality
---------------------------------
<describe your IMPLEMENTATION of the following commands:
jobs, fg, bg, kill, stop, \ˆC, \ˆZ >

Jobs: For this we have a simple for-loop that goes through the each list element of the 
      the job list, get that job entry, and print the entry to the command line.

Foreground: Our fg implementation is designed to take in the jid 
            of the job as a string then it will run that jid against 
            several checks. 

                The first being if the jid is NULL then it 
                will tell the user that the job id is missing. 

                The Next Check will compare the jid to the value of zero
                if this is true then it prints no such job to the terminal.

                Once we pass those checks we atoi the jid to and integer
                which we then check if it is less than zero or NULL if this is true
                we print and error message.

                Else, with the job being valid, we get the job from the job list that 
                matches the jid we have. We then print the job to the command line. 
                Check the terminal state of the job and if it is saved we give the terminal
                to the process group else it is being run for the first time and we assign
                the terminal to NULL.

                We then call killpg to send the SIGCONT signal.
                Set the job status to FOREGROUND.
                Wait for all processes in the current job to be finished.
                Sample the current terminal sstate as the "last good state".
                Finally ending with giving the terminal back to the shell.

Background: Our background functions operates identically to the foreground in terms of its
            error checks.

            Where it differs is when we have a valid jid.
            From there we simply set the status of the job to the BACKGROUND.
            then call killpg to send the SIGCONT signal.

Kill: Much like the fore and backgrounds the error messages are thge same.
      
      
      Where it differs is that when we have a valid job we just
      call killpg to send the SIGKILL signal.

Stop: Like the previous jobs it has the same error checks for invalid jids.

      We then call killpg to sent the SIGSTOP signal.
      Then check if the status of the job is FOREGROUND.
      If so we termstate save the current jobs saved_tty_state.
      after the if check for that we set the jobs status to STOPPED.


Description of Extended Functionality
-------------------------------------
<describe your IMPLEMENTATION of the following functionality:
I/O, Pipes, Exclusive Access >


List of Additional Builtins Implemented
---------------------------------------
(Written by Your Team)

Change Directory (cd): The chage director function is designed to allow for the user 
                       to transverse the files and directories in the cush.

                       We first create several variables to hold the data we need for the
                       previos filepath.
                       We then save the current directory into the buffer and set an 
                       error code to zero (for no error).

                       We then check if the path sent to the builtin is either NULL or "~",
                       we set the error code to change the proccesses working directory then to
                       the PATH named "HOME" and it brings us back to the home directory.

                       Else if we then run a check to see if the user is trying to cd to the previous directory.
                       When doing this we have an inner check to see if the previous directory was set, if
                       it wasnt then we print an error message. Else we set the error code to change the 
                       proccesses working directory to the previous directory.

                       Else we set the error code to change the proccesses working directory to the path given in the
                       command line.

                       We have one final error check to see if changing the directory failed.
                       If so we print an error, Else we store the current directory we are in to the previos directory



History: For the history builtin we make use of the included library ()
         and using a for-loop we print out to the terminal the index of the command in the history
         and the name of the command itself.
