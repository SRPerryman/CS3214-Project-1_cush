/*
 * cush - the customizable shell.
 *
 * Developed by Godmar Back for CS 3214 Summer 2020 
 * Virginia Tech.  Augmented to use posix_spawn in Fall 2021.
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

/* Since the handed out code contains a number of unused functions. */
#pragma GCC diagnostic ignored "-Wunused-function"

#include "termstate_management.h"
#include "signal_support.h"
#include "shell-ast.h"
#include "utils.h"
#include "spawn.h"

// WHAT WE NEED BASED ON THE VIDEO, SPECS, AND CODE WE HAVE
/*
    a way to stop jobs and keep track of them
    a way to execute the jobs based on the commands given in the command line
    a way to create the pipelines we need
    a way to handle all the child errors in the handle_child_status

    Test commit
*/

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
// Possibility for a custom prompt?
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

static void cmd_line_handler(struct ast_command_line *cline);
static int builtin_check(char *cmd_name);
static void foreground(char *jid);
static void background(char *jid);
static void jobs(void);
static void kill(char *jid);
static void stop(char *jid);

//////////////////////////////////////////////////////////////////
/*     Declarations for our personal functions will go here     */
//////////////////////////////////////////////////////////////////

// Stopped job variables
// static int num_of_stp_job = 0; // the total number of stopped jobs 
// static int stpped_jobs[MAXJOBS]; //an array to store all the stopped jobs

/* Return job corresponding to jid */
static struct job * 
get_job_from_jid(int jid)
{
    if (jid > 0 && jid < MAXJOBS && jid2job[jid] != NULL)
        return jid2job[jid];

    return NULL;
}

/* Add a new job to the job list */
static struct job *
add_job(struct ast_pipeline *pipe)
{
    struct job * job = malloc(sizeof *job);
    job->pipe = pipe;
    job->num_processes_alive = 0;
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

// /* Add a stopped job
// * This should be called to add a job to the array once it has been stopped
// * that way we can keep track of what jobs have been stopped
// */
// static void
// add_to_stpped_arr(struct job *job){
//     int job_id = job->jid
//     stpped_jobs[num_of_stp_job] = job_id;
//     num_of_stp_job +=1;
// }
// /* Removes a job from the stopped job array */
// static void
// rem_from_stpped_arr(struct job *job){
//     int job_id = job->jid
//     int i =0;
//     bool stopped_job = false;

//     while(i < num_of_stp_job){
        
//         if( job_id == stpped_jobs[i]){
//             stopped_job = true;
//         }

//         if(stopped_job == true){
//             // we have to remove the job from the array then, if I remember my cs2505 correctly we have to shift the array over
//             if( i < num_of_stp_job - 1){
//                 stpped_jobs[i] = stpped_jobs[i+1];

//             }
//             else if( i == num_of_stp_job - 1){
//                 stpped_jobs[i] = 0;
//             }
//         }
//     }
//     // once it finished the while loop if they found a matching job and removed it decrement the number of stopped jobs
//     if(stopped_job == true){
//         num_of_stp_job -= 1;
//     }
// }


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
    free(job);
}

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

/*
 * Suggested SIGCHLD handler.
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
    struct list_elem *jb; // Job List variable
    struct job* jobs = NULL; // Job variable

    // We have to loop through the job list to find the job witht eh correct pid
    for( jb = list_begin(&job_list); jb != list_end(&job_list); jb = list_next(jb)){
        jobs = list_entry(jb, struct job, elem);
        if(jobs->jid == pid){
            break;
        }
        jobs = NULL;
    }

    if (jobs == NULL) { // If no job exists with that pid
        utils_fatal_error("No current jobs match this pid");
    }
    else{ // There exists a job with the pid

        //here is where we would check the noted WIF* errors
        /* NOTED WIF* errors website:
                https://www.gnu.org/software/libc/manual/html_node/Process-Completion-Status.html
                we need the WIFSIGNALED as is noted in specs
                    - Look into the signal messeges that can be passed
                    - signal numbers can be found at: (may be helpful)
                        https://faculty.cs.niu.edu/~hutchins/csci480/signals.htm#:~:text=SIGINT%20is%20a%20signal%20generated,the%20alarm%20function%20goes%20off.
                we need WIFSTOPPED for the stopped jobs
        */

       //based on the specs and lecture we know that a job can be:
       //                                    done and finished (WIFEXITED)
       //                                    terminated for some error/signal or (WIFSIGNALED)
       //                                    stopped by the user (WIFSTOPPED)


        if(WIFEXITED(status)){ // if the program exited then the number of processes alive drops by one and nothing else cause it was successful
            jobs->num_processes_alive -= 1;
        }
        else if(WIFSIGNALED(status)){
            // Here we need to take into consideration if a signal killed the child process and give the error message accordingly
            /* Most Popular signals
                - 2, interupt from keyboard (ie Ctrl + C)
                - 6, aborted process
                - 8, floating point exception
                - 9, forced-termination signal
                - 11, Segfault
                - 15, process termination

            */
            if(WTERMSIG(status) == 2){ // interupt from keyboard (ie Ctrl + C)
                utils_error("process interupted by user\n");
            }
            else if(WTERMSIG(status) == 6){ // process was aborted
                utils_error("process aborted\n");
            }
            else if(WTERMSIG(status) == 8){ // encountered floating point exception
                utils_error("floating point exception\n");
            }
            else if(WTERMSIG(status) == 9){ // process was forcfully terminated
                utils_error("Forced-process termination\n");
            }
            else if(WTERMSIG(status) == 11){ // encountered seg fault
                utils_error("Seg Fault\n");
            }
            else if(WTERMSIG(status) == 15){ // got the termination signal
                utils_error("Process termination\n");
            }
            else{ // print statement for any other signals that we missed
                printf(WTERMSIG(status));
            }
            jobs->num_processes_alive -= 1;
        }
        else if(WIFSTOPPED(status)){
            /* This is where it would fall if the job was stopped
                we need to:
                    1. set the status
                    2. get the signal that stopped it
                    3. was the job stopped in the fore or background

            */
           // NOTE THIS STILL NEEDS WORK I BELEIVE.
            jobs->status = STOPPED; // set stuatus
            int signal = WSTOPSIG(status); // get signal

            // Check if the job was in the foreground when it stopped
            if(jobs->status == FOREGROUND){
                // If so save the terminal state then print the job to the terminal
                termstate_save(&jobs -> saved_tty_state);
                print_job(jobs);
            }
            else{ // If it was in the background check to see if the signal variable was any of these
                if(signal == SIGTTOU || signal == SIGTTIN){
                    // If so set the status of jobs to NEEDSTERMINAL
                    jobs -> status = NEEDSTERMINAL;
                }
                else{
                    // Else just print the job
                    print_job(jobs);
                }
            }
        }
        termstate_give_terminal_back_to_shell();// return the terminal to the shell once finished
    }
}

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

        if (cmdline == NULL)  /* User typed EOF */
            break;

        struct ast_command_line * cline = ast_parse_command_line(cmdline);
        free (cmdline);
        if (cline == NULL)                  /* Error in command line */
            continue;

        if (list_empty(&cline->pipes)) {    /* User hit enter */
            ast_command_line_free(cline);
            continue;
        }

        /* struct ast_command_line : cline
         * Process:
         *      (1) Loop through all the struct ast_pipelines
         *      (2) Get first ast_command in each ast_pipeline and determine
         *          if ast_pipeline represents a job or a builtin 
         *          - Use: (builtin_check(command->argv[0]))
         *      (3) If builtin_check returns one of valid integers (see switch below),
         *          execute built-in command
         *      (3) Else, if builtin_check returns invalid (-1), create job using the
         *          ast_pipeline.
         * See numbering inside cmd_line_handler to see process.
         */
        cmd_line_handler(cline);

        ast_command_line_print(cline);      /* Output a representation of
                                               the entered command line */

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

/* This function checks for all built-ins and returns
 * an int signifying what command was sent in.
 */
static int
builtin_check(char *cmd_name) {
    if (strcmp(cmd_name, "fg") == 0) {
        return 1;
    } else if (strcmp(cmd_name, "bg") == 0) {
        return 2;
    } else if (strcmp(cmd_name, "jobs") == 0) {
        return 3;
    } else if (strcmp(cmd_name, "kill") == 0) {
        return 4;
    } else if (strcmp(cmd_name, "stop") == 0) {
        return 5;
    } else if (strcmp(cmd_name, "exit") == 0) {
        return 0;
    } else {
        printf("%s: No such file or directory\n", cmd_name);
        return -1;
    }
}

/* This function will handle the process of calling all other functions,
 * including if all the pipelines are jobs or built-ins.
 */
static void 
cmd_line_handler(struct ast_command_line *cline) {
    struct list_elem *curr_pipe;
    /* (1) Loop through all the struct ast_pipelines */
    for (curr_pipe = list_begin(&(cline->pipes)); curr_pipe != list_end(&(cline->pipes)); curr_pipe = list_next(curr_pipe)) {
        /* (2) Get the first struct ast_command from each pipeline */
        struct ast_pipeline *pipeline = list_entry(curr_pipe, struct ast_pipeline, elem);
        struct list_elem *curr_cmd = list_begin(&pipeline->commands);
        struct ast_command * first_command = list_entry(curr_cmd, struct ast_command, elem);
        /* (2) and determine if the command is a job or a built-in. */
        int parsed = builtin_check(first_command-> argv[0]);
        switch (parsed) {
            /* (3) If builtin_check returns a valid int, call the corresponding function */
            struct job *newjob;
            case 0: /* argv[0] = "exit" */
                exit(0);
            case 1: /* argv[0] = "fg" */
                foreground(first_command->argv[1]);
                break;
            case 2: /* argv[0] = "bg" */
                background(first_command->argv[1]);
                break;
            case 3: /* argv[0] = "jobs" */
                jobs();
                break;
            case 4: /* argv[0] = "kill" */
                kill(first_command->argv[1]);
                break;
            case 5: /* argv[0] = "stop" */
                kill(first_command->argv[1]);
                break;
            /* Else, posix_spawn the job */
            default: /* argv[0] is not a built-in, -1 returns */
                for (; curr_cmd != list_end(&pipeline->commands); curr_cmd = list_next(curr_cmd)) {        
                }
                break;
        }    
    }
}

/* This is the self-implementation of the fg built-in, called
 * either when bringing a job to the foreground, or simply when
 * starting a job that needs to run in the background.
 * 
 * Takes the jid, use jid2job on it to get the job structure,
 * and call its pipeline 
 */
static void 
foreground(char *jid) {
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
        return;
    } else if (job_id < 0 || jid2job[job_id] == NULL) {
        printf("fg %d: No such job\n", job_id);
        return;
    } else {
        /* If child is stopped, send SIGCONT to pgrp.
         * Then regardless, bring background job to
         * foreground and give job terminal control.
         * 
         * Additionally, call wait_for_job() on the job.
         */
    }
    return;
}


static void
background(char *jid) {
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
        return;
    } else if (job_id < 0 || jid2job[job_id] == NULL) {
        printf("bg %d: No such job\n", job_id);
        return;
    } else {
        /* If provided a valid jobid, set the job's status to
         * BACKGROUND (it should be STOPPED from a CTRL+Z or STOP).
         * If job is already in background, print
         * "bg: <jobid> already in background"
         */
    }
    return;
}


static void
jobs(void) {
    for (struct list_elem * e = list_begin(&job_list); e != list_end(&job_list); e = list_next(e)) {
        struct job * to_print = list_entry(e, struct job, elem);
        print_job(to_print);
    }
}


static void
kill(char *jid) {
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
        return;
    } else if (job_id < 0 || jid2job[job_id] == NULL) {
        printf("kill %d: No such job\n", job_id);
        return;
    } else {
        /* If provided a valid jobid, set the job's status to TERMINATED
         */
    }
    return;
}


static void
stop(char *jid) {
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
        return;
    } else if (job_id < 0 || jid2job[job_id] == NULL) {
        printf("kill %d: No such job\n", job_id);
        return;
    } else {
        /* If provided a valid jobid, set the job's status to STOPPED
         */
    }
    return;
}