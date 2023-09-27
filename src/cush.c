/*
 * cush - the customizable shell.
 *
 * Developed by Godmar Back for CS 3214 Summer 2020 
 * Virginia Tech.  Augmented to use posix_spawn in Fall 2021.
 * 
 * Team Members:
 * Kevin Chen
 * Shayne Perryman
 */

#define _GNU_SOURCE    1
#include <stdio.h>
#include <readline/readline.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <sys/wait.h>
#include <assert.h>
#include <fcntl.h>
#include <errno.h>
#include <readline/history.h>

/* Since the handed out code contains a number of unused functions. */
#pragma GCC diagnostic ignored "-Wunused-function"

#include "termstate_management.h"
#include "signal_support.h"
#include "shell-ast.h"
#include "utils.h"
#include "../posix_spawn/spawn.h"

static void handle_child_status(pid_t pid, int status);

static void
usage(char *progname)
{
    printf("Usage: %s -h\n"
        " -h            print this help\n",
        progname);

    exit(EXIT_SUCCESS);
}

/* Build a prompt */
static char *
build_prompt(void)
{
    return strdup("cush> ");
}

enum job_status {
    FOREGROUND,     /* job is running in foreground.  Only one job can be
                       in the foreground state. */
    BACKGROUND,     /* job is running in background */
    STOPPED,        /* job is stopped via SIGSTOP */
    NEEDSTERMINAL,  /* job is stopped because it was a background job
                       and requires exclusive terminal access */
    FINISHED        /* job is finished in the background */
};

struct job {
    struct list_elem elem;   /* Link element for jobs list. */
    struct ast_pipeline *pipe;  /* The pipeline of commands this job represents */
    int     jid;             /* Job id. */
    enum job_status status;  /* Job status. */ 
    int  num_processes_alive;   /* The number of processes that we know to be alive */
    struct termios saved_tty_state;  /* The state of the terminal when this job was 
                                        stopped after having been in foreground */
    
    pid_t * pids;               /* Array of pids in the job/pipeline */
    pid_t pgid;                 /* The pgid of this job */
    int num_pipes;              /* Used for piping; keeps track of how many pipes we should make */
    int ** pipe_fds;             /* For holding all pipe fds */
    bool tty_saved;             /* To keep track of if terminal state has ever been saved. */
    /* Add additional fields here if needed. */
};

/* Utility functions for job list management.
 * We use 2 data structures: 
 * (a) an array jid2job to quickly find a job based on its id
 * (b) a linked list to support iteration
 */
#define MAXJOBS (1<<16)
static struct list job_list;
static struct job * jid2job[MAXJOBS];

//////////////////////////////////////////////////////////////////
/*     Declarations for our personal functions will go here     */
//////////////////////////////////////////////////////////////////

/* Maintenace stuff: 
   get_job_from_pid: For use in handle_child_signal 
   clear_finished_jobs: Used to clear all killed and finished jobs
   print_job_plus: specifically used for jobs handled with Ctrl+Z (SIGTSTP) */
static struct job * get_job_from_pid(pid_t pid);
static void clear_finished_jobs(void);
static void print_job_plus(struct job * job);

/* To run everything, built-ins and jobs*/
static void cmd_line_handler(struct ast_command_line *cline);

/* For built-in (basic) commands */
static bool pipe_builtin_check(struct ast_pipeline * pipe);
static bool builtin_check(struct ast_command * command);
static void exit_builtin(void);
static void foreground(char * jid);
static void background(char * jid);
static void jobs(void);
static void kill_builtin(char * jid);
static void stop(char *jid);

/* For pipes and I/O redirection (advanced) commands  (LOL NONE) */

/* For cd */
static void change_directory(char * path);
/* "cd -" will print previous directory and switch to it, so
   we need a char array to save the last directory outside the
   function so that we don't lose it after the function call */
static char prev_dir[256]; 

/* For history */
static char * hist_expansion(char * to_expand);
static void history_builtin(void);

//////////////////////////////////////////////////////////////////
/*     Declarations for our personal functions will go here     */
//////////////////////////////////////////////////////////////////

/* Return job corresponding to jid */
static struct job * 
get_job_from_jid(int jid)
{
    if (jid > 0 && jid < MAXJOBS && jid2job[jid] != NULL)
        return jid2job[jid];
    return NULL;
}

/* Takes a pid and returns a struct job pointer that contains the pid
 * as part of its process group. In the off chance it doesn't
 * find the pid (should be impossible within the scope of this
 * project), return NULL.
 */
static struct job *
get_job_from_pid(pid_t pid) {
    struct job * pid_job = NULL;
    for (struct list_elem * e = list_begin(&job_list); e != list_end(&job_list); e = list_next(e)) {
        pid_job = list_entry(e, struct job, elem);
        for (int i = 0; i < list_size(&pid_job->pipe->commands); i++) {
            if (pid_job->pids[i] == pid) {
                return pid_job;
            }
        }
    }
    return pid_job;
}

/* Add a new job to the job list */
static struct job *
add_job(struct ast_pipeline *pipe)
{
    struct job * job = malloc(sizeof *job);
    job->pipe = pipe;
    job->num_processes_alive = 0;
    job->tty_saved = false;
    job->pids = calloc(list_size(&pipe->commands), sizeof(pid_t));
    job->num_pipes = list_size(&pipe->commands) - 1;
    if (job->num_pipes > 0) {
        job->pipe_fds = calloc(job->num_pipes, sizeof(int*));
        for (int i = 0; i < job->num_pipes; i++) {
            job->pipe_fds[i] = calloc(2, sizeof(int));
            pipe2(job->pipe_fds[i], O_CLOEXEC);
        }
    }
    list_push_back(&job_list, &job->elem);
    for (int i = 1; i < MAXJOBS; i++) {
        if (jid2job[i] == NULL) {
            jid2job[i] = job;
            job->jid = i;
            return job;
        }
    }
    fprintf(stderr, "Maximum number of jobs exceeded\n");
    abort();
    return NULL;
}

/* Delete a job.
 * This should be called only when all processes that were
 * forked for this job are known to have terminated.
 */
static void
delete_job(struct job *job)
{
    int jid = job->jid;
    assert(jid != -1);
    jid2job[jid]->jid = -1;
    jid2job[jid] = NULL;
    ast_pipeline_free(job->pipe);

    /* Deletes all process IDs from the pids list */
    free(job->pids);
    /* Deletes all pipes from the pids list */
    if (job->num_pipes > 0) {
        for (int i = 0; i < job->num_pipes; i++) {
            free(job->pipe_fds[i]);
        }
        free(job->pipe_fds);
    }
    free(job);
}

/* Clears all jobs that have no more processes alive.
 * This should be called before and after parsing through
 * each job (pipeline), in order to not conflict data structures.
 */
static void
clear_finished_jobs(void) {
    for (struct list_elem * e = list_begin(&job_list); e != list_end(&job_list); ) {
        struct job * job = list_entry(e, struct job, elem);
        if (job -> num_processes_alive == 0) {
            e = list_remove(e); /* Have to remove the list element first, otherwise intrusive list breaks. */
            delete_job(job); /* Clears job */
        }
        else {
            e = list_next(e); /* Otherwise, skip directly to next job */
        }
    }
}

/* Gets the corresponding output text based on the job's status. */
static const char *
get_status(enum job_status status)
{
    switch (status) {
    case FOREGROUND:
        return "Foreground";
    case BACKGROUND:
        return "Running";
    case STOPPED:
        return "Stopped";
    case NEEDSTERMINAL:
        return "Stopped (tty)";
    case FINISHED:
        return "Done";
    default:
        return "Unknown";
    }
}

/* Print the command line that belongs to one job. */
static void
print_cmdline(struct ast_pipeline *pipeline)
{
    struct list_elem * e = list_begin (&pipeline->commands); 
    for (; e != list_end (&pipeline->commands); e = list_next(e)) {
        struct ast_command *cmd = list_entry(e, struct ast_command, elem);
        if (e != list_begin(&pipeline->commands))
            printf("| ");
        char **p = cmd->argv;
        printf("%s", *p++);
        while (*p)
            printf(" %s", *p++);
    }
}

/* Print a job */
static void
print_job(struct job *job)
{
    printf("[%d]\t%s\t\t(", job->jid, get_status(job->status));
    print_cmdline(job->pipe);
    printf(")\n");
}

/* Prints a job based on regular shell:
   Adds a "+" sign after the job id if stopped with Ctrl-Z (SIGTSTP) */
static void
print_job_plus(struct job * job) {
    printf("[%d]+\t%s\t\t(", job->jid, get_status(job->status));
    print_cmdline(job->pipe);
    printf(")\n");
}

/* Suggested SIGCHLD handler.
 *
 * Call waitpid() to learn about any child processes that
 * have exited or changed status (been stopped, needed the
 * terminal, etc.)
 * Just record the information by updating the job list
 * data structures.  Since the call may be spurious (e.g.
 * an already pending SIGCHLD is delivered even though
 * a foreground process was already reaped), ignore when
 * waitpid returns -1.
 * Use a loop with WNOHANG since only a single SIGCHLD 
 * signal may be delivered for multiple children that have 
 * exited. All of them need to be reaped.
 */
static void
sigchld_handler(int sig, siginfo_t *info, void *_ctxt)
{
    pid_t child;
    int status;

    assert(sig == SIGCHLD);

    while ((child = waitpid(-1, &status, WUNTRACED|WNOHANG)) > 0) {
        handle_child_status(child, status);
    }
}

/* Wait for all processes in this job to complete, or for
 * the job no longer to be in the foreground.
 * You should call this function from a) where you wait for
 * jobs started without the &; and b) where you implement the
 * 'fg' command.
 * 
 * Implement handle_child_status such that it records the 
 * information obtained from waitpid() for pid 'child.'
 *
 * If a process exited, it must find the job to which it
 * belongs and decrement num_processes_alive.
 *
 * However, note that it is not safe to call delete_job
 * in handle_child_status because wait_for_job assumes that
 * even jobs with no more num_processes_alive haven't been
 * deallocated.  You should postpone deleting completed
 * jobs from the job list until when your code will no
 * longer touch them.
 *
 * The code below relies on `job->status` having been set to FOREGROUND
 * and `job->num_processes_alive` having been set to the number of
 * processes successfully forked for this job.
 */
static void
wait_for_job(struct job *job)
{
    assert(signal_is_blocked(SIGCHLD));

    while (job->status == FOREGROUND && job->num_processes_alive > 0) {
        int status;

        pid_t child = waitpid(-1, &status, WUNTRACED);

        // When called here, any error returned by waitpid indicates a logic
        // bug in the shell.
        // In particular, ECHILD "No child process" means that there has
        // already been a successful waitpid() call that reaped the child, so
        // there's likely a bug in handle_child_status where it failed to update
        // the "job" status and/or num_processes_alive fields in the required
        // fashion.
        // Since SIGCHLD is blocked, there cannot be races where a child's exit
        // was handled via the SIGCHLD signal handler.
        if (child != -1)
            handle_child_status(child, status);
        else
            utils_fatal_error("waitpid failed, see code for explanation");
    }
}

/* Given function for handling child status. */
static void
handle_child_status(pid_t pid, int status)
{
    assert(signal_is_blocked(SIGCHLD));

    /* To be implemented. 
     * Step 1. Given the pid, determine which job this pid is a part of
     *         (how to do this is not part of the provided code.)
     * Step 2. Determine what status change occurred using the
     *         WIF*() macros.
     * Step 3. Update the job status accordingly, and adjust 
     *         num_processes_alive if appropriate.
     *         If a process was stopped, save the terminal state.
     */

    /* Step 1. Get job from pid */
    struct job * job = get_job_from_pid(pid);

    if (WIFSTOPPED(status)) {
        if (WSTOPSIG(status) == SIGTSTP) {
            job->status = STOPPED;
            termstate_save(&job->saved_tty_state);
            job->tty_saved = true;
            killpg(job->pgid, SIGSTOP);
            print_job_plus(job);
        } else if (WSTOPSIG(status) == SIGTTOU || WSTOPSIG(status) == SIGTTIN) {
            job->status = NEEDSTERMINAL;
            killpg(job->pgid, SIGSTOP);
        }
    } else if (WIFEXITED(status)) {
        /* From Colin: only sample if process exited with 0, the 
           job was in the foreground, and all processes are complete. */
        job->num_processes_alive--;
        if (WEXITSTATUS(status) == 0 && job->status == FOREGROUND && job->num_processes_alive == 0) {
            termstate_sample();
        } else if (WEXITSTATUS(status) == 0 && job->status == BACKGROUND && job->num_processes_alive == 0) {
            printf("[%d]\tDone\n", job->jid);
        }
    } else if (WIFSIGNALED(status)) {
        job->num_processes_alive--;
        if (WTERMSIG(status) == SIGINT) {
            printf("^C\n");
        } else {
            printf("%s\n", strsignal(status));
        }
    }
}

/* Handles the main loop for printing the prompt, saving the command line
 * for the history built in, and sending the command line off to run 
 * any built-ins or jobs if it was a valid command line.
 */
int
main(int ac, char *av[])
{
    int opt;

    /* Process command-line arguments. See getopt(3) */
    while ((opt = getopt(ac, av, "h")) > 0) {
        switch (opt) {
        case 'h':
            usage(av[0]);
            break;
        }
    }

    list_init(&job_list);
    signal_set_handler(SIGCHLD, sigchld_handler);
    termstate_init();

    /* Read/eval loop. */
    for (;;) {

        /* If you fail this assertion, you were about to enter readline()
         * while SIGCHLD is blocked.  This means that your shell would be
         * unable to receive SIGCHLD signals, and thus would be unable to
         * wait for background jobs that may finish while the
         * shell is sitting at the prompt waiting for user input.
         */
        assert(!signal_is_blocked(SIGCHLD));

        /* If you fail this assertion, you were about to call readline()
         * without having terminal ownership.
         * This would lead to the suspension of your shell with SIGTTOU.
         * Make sure that you call termstate_give_terminal_back_to_shell()
         * before returning here on all paths.
         */
        assert(termstate_get_current_terminal_owner() == getpgrp());

        /* Do not output a prompt unless shell's stdin is a terminal */
        char * prompt = isatty(0) ? build_prompt() : NULL;
        char * cmdline = readline(prompt);
        free (prompt);

        /* Based on cush-gback, any command not specifically starting with ! is added to the history list as is, 
           with the exception: if string is "!", then add just that to the history list, print the "No such file or directory"
           message, and move on. */
        if (strcmp(cmdline, "!") == 0) {
            printf("!: No such file or directory\n");
            add_history(cmdline);
            free(cmdline);
            continue;
        }
        if (cmdline[0] != '!') {
            add_history(cmdline);
        }

        if (cmdline == NULL)  /* User typed EOF */
            break;

        /* This will be used for determining whether we parse the expanded string or just cmdline */
        char * hist_expanded = NULL;
        if (cmdline[0] == '!') { /* Needs expansion. We only take care of this if nothing else precedes this */
            /* Will return expanded string if okay, otherwise NULL */
            hist_expanded = hist_expansion(cmdline); 
        }

        /* Parse as "normal", except parse the expanded string if one was returned. */
        struct ast_command_line * cline = (hist_expanded == NULL) ? ast_parse_command_line(cmdline) : ast_parse_command_line(hist_expanded);
        free (cmdline); 
        if (hist_expanded != NULL) {
            free(hist_expanded);
        }

        if (cline == NULL)                  /* Error in command line */
            continue;

        if (list_empty(&cline->pipes)) {    /* User hit enter */
            ast_command_line_free(cline);
            continue;
        }

        /* Block all signals, delete finished jobs, and start
           parsing through the command line (will involve clearing
           complete jobs between each pipe). Only after completing
           should the signal be unblocked. */
        signal_block(SIGCHLD);
        clear_finished_jobs();
        cmd_line_handler(cline);
        signal_unblock(SIGCHLD);

        /* Free the command line.
         * This will free the ast_pipeline objects still contained
         * in the ast_command_line.  Once you implement a job list
         * that may take ownership of ast_pipeline objects that are
         * associated with jobs you will need to reconsider how you
         * manage the lifetime of the associated ast_pipelines.
         * Otherwise, freeing here will cause use-after-free errors.
         */
         ast_command_line_free(cline);
    }
    return 0;
}

/* This function will handle the process of calling all other functions,
 * including if all the pipelines are jobs or built-ins.
 */
static void 
cmd_line_handler(struct ast_command_line *cline) {

    /* (1) Loop through all the struct ast_pipelines */
    for (struct list_elem * e = list_begin(&cline->pipes); e != list_end(&cline->pipes); ) {

        /* (2) Get the first struct ast_command from each pipeline */
        struct ast_pipeline *curr_pipe = list_entry(e, struct ast_pipeline, elem);
        e = list_remove(e);

        /* (3) Check if the pipe contains any built-ins (This will run all built-ins if found) */
        if (!pipe_builtin_check(curr_pipe)) {

            /* (4) If no built-ins were found, start the process of adding a new job.
               We set pgrp_id to 0 first because this allows us to guarantee that we
               pass it in to the first posix_spawnp (and change it after), which in
               turn sets the first process's (command) pid to be the job's pgid.
               This will be done manually as posix_spawnp stores the pid of the child
               process in pgrp_id. */
            struct job * new_job = add_job(curr_pipe);
            new_job->status = curr_pipe->bg_job ? BACKGROUND : FOREGROUND;
            pid_t pgrp_id = 0;
            int new_process_index = 0;
            int curr_pipe_fd = 0;
            for (struct list_elem * f = list_begin(&curr_pipe->commands); f != list_end(&curr_pipe->commands); f = list_next(f)) {
                struct ast_command * curr_cmd = list_entry(f, struct ast_command, elem);
                
                /* (4a) Setting up variables to use in posix_spawnp */
                pid_t pid = 0;
                posix_spawn_file_actions_t file_attr;
                posix_spawn_file_actions_init(&file_attr);
                posix_spawnattr_t spawn_attr;
                posix_spawnattr_init(&spawn_attr);
                extern char ** environ; 

                if (pgrp_id == 0) { /* (5A) If this is the first process of the chain: */
                    /* (a) Since this is the first process, check if it needs to dup2 the stderr to stdout
                           and then dup2 stdout to the pipe write end (odd-number-index) */
                    if (new_job->num_pipes > 0) {
                        /* Close stdout first, then reopen and link it to the pipe */
                        posix_spawn_file_actions_addclose(&file_attr, 1);
                        posix_spawn_file_actions_adddup2(&file_attr, new_job->pipe_fds[curr_pipe_fd][1], 1);
                        curr_pipe_fd++;
                    }
                    /* (b) Since this is the first process, check if we need to redirect input from a file
                           using the ast_pipeline's iored_input field. */
                    if (curr_pipe->iored_input != NULL) {
                        posix_spawn_file_actions_addclose(&file_attr, 0);
                        /* Opens it in read-only mode, then sets the permission bits to 0444 to give read to user, group, and others */
                        posix_spawn_file_actions_addopen(&file_attr, 0, curr_pipe->iored_input, O_RDONLY, 0444);
                    }
                    /* (b) Additionally, since the process may be the only one, check if the stdout needs to be redirected to a file */
                    if (new_job->num_pipes == 0) {
                        /* If the first process is also the last process and there is a file to send output to: */
                        if (curr_pipe->iored_output != NULL) {
                            posix_spawn_file_actions_addclose(&file_attr, 1);
                            int signals = curr_pipe->append_to_output ? O_WRONLY | O_CREAT | O_APPEND : O_WRONLY | O_CREAT;
                            /* Flags: Write-Only, Create File (if it doesn't exist), and append if & was attached
                               Mode: 0666 just so we can read and write to the file (but not execute) */
                            posix_spawn_file_actions_addopen(&file_attr, 1, curr_pipe->iored_output, signals, 0666);
                        }
                    }
                    /* If the process needs to redirect stderr as well, point it to the standard output (which should already be redirected) */
                    if (curr_cmd->dup_stderr_to_stdout) {
                        posix_spawn_file_actions_adddup2(&file_attr, 1, 2);
                    }
                    /* (c) Set the flags for process groups based on if it's a foreground or background job */
                    if (curr_pipe->bg_job) { /* (i) If the process has "&" attached and is to be run in the background */
                        posix_spawnattr_setflags(&spawn_attr, POSIX_SPAWN_SETPGROUP);
                    } else { /* (ii) Otherwise, this job needs to be run as a foreground job */
                        posix_spawnattr_tcsetpgrp_np(&spawn_attr, termstate_get_tty_fd());
                        posix_spawnattr_setflags(&spawn_attr, POSIX_SPAWN_TCSETPGROUP | POSIX_SPAWN_SETPGROUP);
                    }
                } else { /* (5B) Else, for all other child processes in the sequence: */
                    /* (a) Check if there are pipes to be connected into this process's input and output */
                    if (new_job->num_pipes > 0) {
                        /* Close stdin first, then reopen and link it to the pipe */
                        posix_spawn_file_actions_addclose(&file_attr, 0);
                        posix_spawn_file_actions_adddup2(&file_attr, new_job->pipe_fds[curr_pipe_fd - 1][0], 0);
                        if (curr_pipe_fd != new_job->num_pipes) {
                            /* If the process is not last, close stdout first and redirect it to the pipe*/
                            posix_spawn_file_actions_addclose(&file_attr, 1);
                            posix_spawn_file_actions_adddup2(&file_attr, new_job->pipe_fds[curr_pipe_fd][1], 1);
                        }
                        curr_pipe_fd++;
                    }
                    /* (b) Check that the process might be the final one in the pipeline. If yes, check if
                           stdout needs to be redirected into a file. */
                    if (f == list_back(&curr_pipe->commands)) {
                        if (curr_pipe->iored_output != NULL) {
                            posix_spawn_file_actions_addclose(&file_attr, 1);
                            int signals = curr_pipe->append_to_output ? O_WRONLY | O_CREAT | O_APPEND : O_WRONLY | O_CREAT;
                            /* Flags: Write-Only, Create File (if it doesn't exist), and append if & was attached
                               Mode: 0666 just so we can read and write to the file (but not execute) */
                            posix_spawn_file_actions_addopen(&file_attr, 1, curr_pipe->iored_output, signals, 0666);
                        }
                    }
                    /* If the process needs to redirect stderr as well, point it to the standard output (which should already be redirected) */
                    if (curr_cmd->dup_stderr_to_stdout) {
                        posix_spawn_file_actions_adddup2(&file_attr, 1, 2);
                    }
                    /* (c) Set the flags for process groups based on if it's a foreground or background job */
                    if (curr_pipe->bg_job) { /* (i) If the process is a background process */
                        posix_spawnattr_setpgroup(&spawn_attr, new_job->pgid);
                        posix_spawnattr_setflags(&spawn_attr, POSIX_SPAWN_SETPGROUP);
                    } else { /* (ii) Otherwise, if it needs terminal access (foreground) */
                        posix_spawnattr_setpgroup(&spawn_attr, new_job->pgid);
                        posix_spawnattr_tcsetpgrp_np(&spawn_attr, termstate_get_tty_fd());
                        posix_spawnattr_setflags(&spawn_attr, POSIX_SPAWN_TCSETPGROUP | POSIX_SPAWN_SETPGROUP);
                    } 
                }

                /* (6) Spawn the child: posix_spawnp() !!! */
                int spawned = posix_spawnp(&pid, curr_cmd->argv[0], &file_attr, &spawn_attr, curr_cmd->argv, environ);
                /* (7) Check what happens upon attempting to posix_spawnp. */
                if (spawned != 0) { /* (a) If the child failed to spawn, it will generate an error number. Print this error. */
                    printf("%s: %s\n", curr_cmd->argv[0], strerror(spawned));
                } else { /* (b) If the child did spawn correctly, store and set values. */
                    new_job->pids[new_process_index] = pid;
                    new_process_index++;
                    if (pgrp_id == 0) {
                        pgrp_id = pid;
                        new_job->pgid = pid;
                    }
                    new_job->num_processes_alive++;
                }

                posix_spawnattr_destroy(&spawn_attr);
                posix_spawn_file_actions_destroy(&file_attr);
            }

            /* (8) Close all pipe fds after spawning all processes */
            for (int i = 0; i < new_job->num_pipes; i++) {
                close(new_job->pipe_fds[i][0]);
                close(new_job->pipe_fds[i][1]);
            }

            /* (9) After fully spawning all processes in the pipeline, check whether it was a foreground or background pipeline.
                   In particular, this matters only if the job is in the foreground since foreground flags specifically gave
                   the terminal to the process. If a foreground job was spawned, we must conclude that we already did the process
                   of saving the termstate saved_tty_state, so set saved to true. */
            if (!curr_pipe->bg_job) {
                new_job->tty_saved = true;
                wait_for_job(new_job);
                /* (10) Here is where we want to get rid of all jobs (during the SIGCHLD block) for all previous jobs that still
                        exist but are either complete or killed. I belive this may include this foreground job as well if it concludes. */
                clear_finished_jobs();
                /* (11) Finally, give the terminal back to the shell once the foreground job is either finished or stopped. */
                termstate_give_terminal_back_to_shell();
            }
            else {
                printf("[%d] %d\n", new_job->jid, new_job->pgid);
            }
        }
    }
}

/* This function is an intermediate check for any built-ins
   so that we can insert checks between having a built-in and actually
   running the built-in command. This will be helpful for exit. */
static bool 
pipe_builtin_check(struct ast_pipeline * pipe) {
    bool builtin = false;
    for (struct list_elem * e = list_begin(&pipe->commands); e != list_end(&pipe->commands); e = list_next(e)) {
        struct ast_command * curr_cmd = list_entry(e, struct ast_command, elem);
        if (builtin_check(curr_cmd)) {
            builtin = true;
        }
        if (strcmp(curr_cmd->argv[0], "exit") == 0) {
            ast_pipeline_free(pipe);
            exit(0);
        }
    }
    /* If this pipe was a built-in, the jobs parser won't see the
       pipe. Thus, free the pipe if a built-in was detected. */
    if (builtin) {
        ast_pipeline_free(pipe);
    }
    return builtin;
}

/* This function checks for all built-ins and calls it
 * if the built-in command was found. If it was run, return true
 * to the intermediate checker (pipe_builtin_check).
 */
static bool
builtin_check(struct ast_command * command) {
    char ** args = command->argv;
    if (strcmp(args[0], "exit") == 0) {
        exit_builtin();
        return true;
    } else if (strcmp(args[0], "fg") == 0) {
        foreground(args[1]);
        return true;
    } else if (strcmp(args[0], "bg") == 0) {
        background(args[1]);
        return true;
    } else if (strcmp(args[0], "jobs") == 0) {
        jobs();
        return true;
    } else if (strcmp(args[0], "kill") == 0) {
        kill_builtin(args[1]);
        return true;
    } else if (strcmp(args[0], "stop") == 0) {
        stop(args[1]);
        return true;
    } else if (strcmp(args[0], "cd") == 0) {
        change_directory(args[1]);
        return true;
    } else if (strcmp(args[0], "history") == 0) {
        history_builtin();
        return true;
    }
    return false;
}

/* The builtin function for "exit". Since exit completely
 * leaves the program, clear all jobs from the job list first and exit.
 */
static void
exit_builtin(void) {
    for (struct list_elem * e = list_begin(&job_list); e != list_end(&job_list); ) {
        struct job * job = list_entry(e, struct job, elem);
        e = list_remove(e);
        delete_job(job);
    }
    exit(0);
}

/* The foreground built-in function implementation.
 * If an improper argument is given, print the corresponding error
 * message. Otherwise, print the output line as indicated by the
 * normal shell and check if the job has ever had a saved_tty_state.
 * After, set the status to FOREGROUND and give it the SIGCONT signal.
 * Wait for the job and give the terminal back to the shell upon completion.
 */
static void 
foreground(char * jid) {
    /* Error handling for fg: No arg, 0 (not a string), strings, and job DNE at arg */
    if (jid == NULL) {
        printf("fg: job id missing\n");
        return;
    }
    if (strcmp(jid, "0") == 0) {
        printf("fg %s: No such job\n", jid);
        return;
    }
    int job_id = atoi(jid);
    if (job_id == 0) {
        printf("fg: usage fg <job>\n");
    } else if (job_id < 0 || jid2job[job_id] == NULL) { 
        printf("fg %d: No such job here\n", job_id);  
    } else {
        struct job * curr_job = jid2job[job_id];
        print_cmdline(curr_job->pipe);
        printf("\n");
        if (curr_job->tty_saved) {
            termstate_give_terminal_to(&curr_job->saved_tty_state, curr_job->pgid);
        } else {
            termstate_give_terminal_to(NULL, curr_job->pgid);
            curr_job->tty_saved = true;
        }
        killpg(curr_job->pgid, SIGCONT);
        curr_job->status = FOREGROUND;  
        wait_for_job(curr_job);
        termstate_sample();
        termstate_give_terminal_back_to_shell();
    }
}

/* The background built-in function implementation.
 * If an improper argument is given, print the corresponding error
 * message. Otherwise, give the job in question the BACKGROUND status
 * and give it the SIGCONT signal.
 */
static void
background(char * jid) {
    /* Error handling for bg: No arg, 0 (not a string), strings, and job DNE at arg */
    if (jid == NULL) {
        printf("bg: job id missing\n");
        return;
    }
    if (strcmp(jid, "0") == 0) {
        printf("bg %s: No such job\n", jid);
        return;
    }
    int job_id = atoi(jid);
    if (job_id == 0) {
        printf("bg: usage bg <job>\n");
    } else if (job_id < 0 || jid2job[job_id] == NULL) {
        printf("bg %d: No such job\n", job_id);
    } else {
        jid2job[job_id]->status = BACKGROUND;
        killpg(jid2job[job_id]->pgid, SIGCONT);
    }
    return;
}

/* The jobs built-in function implementation.
 * Prints all jobs currently in the jobs list.
 */
static void
jobs(void) {
    for (struct list_elem * e = list_begin(&job_list); e != list_end(&job_list); e = list_next(e)) {
        struct job * to_print = list_entry(e, struct job, elem);
        print_job(to_print);
    } 
    /* Note: jobs does not remove any completed or terminated jobs for some reason */
    /* Could be that it's done after each command line is parsed? */
    /* Will try calling clear_finished_jobs() after cmd_line_handler() function */
}

/* The kill built-in function implementation.
 * If an improper argument is given, print the corresponding error
 * message. Otherwise, sent the SIGKILL signal to the job.
 * 
 * This function DOES NOT delete the job!
 */
static void
kill_builtin(char * jid) {
    /* Error handling for kill: No arg, 0 (not a string), strings, and job DNE at arg */
    if (jid == NULL) {
        printf("kill: job id missing\n");
        return;
    }
    if (strcmp(jid, "0") == 0) {
        printf("kill %s: No such job\n", jid);
        return;
    }
    int job_id = atoi(jid);
    if (job_id == 0) {
        printf("kill: usage kill <job>\n");
    } else if (job_id < 0 || jid2job[job_id] == NULL) {
        printf("kill %d: No such job\n", job_id);
    } else {
        killpg(jid2job[job_id]->pgid, SIGKILL);
    }
}

/* The stop built-in function implementation.
 * If an improper argument is given, print the corresponding error
 * message. Otherwise, change the job status to STOPPED and give the
 * job the SIGSTOP signal. If the job was in the FOREGROUND state,
 * save the termstate of the job.
 */
static void
stop(char *jid) {
    /* Error handling for stop: No arg, 0 (not a string), strings, and job DNE at arg */
    if (jid == NULL) {
        printf("stop: job id missing\n");
        return;
    }
    if (strcmp(jid, "0") == 0) {
        printf("stop %s: No such job\n", jid);
        return;
    }
    int job_id = atoi(jid);
    if (job_id == 0) {
        printf("stop: usage stop <job>\n");
    } else if (job_id < 0 || jid2job[job_id] == NULL) {
        printf("stop %d: No such job\n", job_id);
    } else {
        killpg(jid2job[job_id]->pgid, SIGSTOP);
        if (jid2job[job_id]->status == FOREGROUND) {
            termstate_save(&jid2job[job_id]->saved_tty_state);
        }
        jid2job[job_id]->status = STOPPED;
    }
    return;
}

/* The cd built-in function implementation.
 * Accepts all arguments, but only changes it if the following
 * arguments are added:
 *  -
 *  ~
 *  valid abs/rel path
 *  no arg
 * 
 * Also stores the last working directory for use with "cd -".
 */
static void
change_directory(char * path) {
    /* Temporarily creates room for the last path (pre-cd) 
       Uses a buffer and a pointer to store the same thing */
    char buffer_path[256];
    char * curr_dir = getcwd(buffer_path, 256);
    int err_code = 0;
    /* and saves the current directory into the buffer.
       Additionally, sets possible err_code to 0 (for no error) */

    /* Check for arguments below */
    if (path == NULL || strcmp(path, "~") == 0) { /* For switching to home */
        err_code = chdir(getenv("HOME"));
    } else if (strcmp(path, "-") == 0) { /* For switching to prev_dir */
        if (prev_dir[0] == '\0') { /* If prev_dir never set, fail and return */
            printf("cd: OLDPWD not set\n");
            return;
        }
        err_code = chdir(prev_dir);
        if (err_code == 0) {
            printf("%s\n", prev_dir);
        }
    } else { /* For switching to given path */
        err_code = chdir(path); /* Attempt to change to the path */
    }

    /* If changing directory failed: */
    if (err_code) {
        printf("%s\n", strerror(errno)); /* errno is from <errno.h> */
    } else { /* Otherwise, store curr_dir (from beginning of function) into prev_dir for "cd -" */
        snprintf(prev_dir, 256, "%s", curr_dir);
    }
}

/* A helper to the built-in history implementation.
 * Expands the first argument if it follows the
 * !!, !n, !-n, or !string format and returns it.
 */
static char *
hist_expansion(char * to_expand) {
    char * expanded;
    int result = history_expand(to_expand, &expanded);
    if (result == 1) { /* If the command was properly expanded */
        add_history(expanded);
        return expanded;
    } else if (result == -1 || result == 2) { /* If some error occurred or we don't plan on executing the expansion*/
        printf("%s\n", expanded); /* Expanded will hold error message or expanded line, but we will not return it */
    }
    return NULL;
}

/* The history built-in function implementation.
 * Takes all entries currently stored in the history list
 * and prints them.
 */
static void 
history_builtin(void) {
    for (int i = history_base; i < history_length + 1; i++) {
        printf("%*d  %s\n", 6, i, history_get(i)->line);
    }
}
