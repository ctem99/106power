/*
 * Why a process ends (106power): the calls terminate_with_payload, abort_with_payload and os_fault_with_payload under
 * the numbers (520, 521, 529) and with the arguments and answers of xnu-12377.121.6 (bsd/kern/kern_exit.c,
 * bsd/kern/kern_sig.c), and the end of a program that broke a guard. The reason is kept with the process until its
 * parent has taken it, and one line of the log tells it. There are no corpses and no reports made by the kernel:
 * a payload is measured, not kept.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kernel.h>
#include <sys/proc_internal.h>
#include <sys/user.h>
#include <sys/kauth.h>
#include <sys/malloc.h>
#include <sys/signalvar.h>
#include <sys/sysproto.h>
#include <sys/wait.h>
#include <sys/reason.h>
#include <sys/guarded.h>
#include <kern/ast.h>
#include <kern/exc_guard.h>
#include <kern/thread.h>
#include <security/audit/audit.h>

int	cansignal(proc_t, kauth_cred_t, proc_t, int, int);
void	psignal_uthread(thread_t, int);

#define REASON_TEXT	1024	/* of a program's text, what is kept of it */

struct os_reason {
	uint32_t	osr_namespace;
	uint64_t	osr_code;
	uint64_t	osr_flags;
	uint32_t	osr_payload;	/* bytes of data the program gave with it */
	int		osr_signal;
	size_t		osr_size;	/* of this struct with its text */
	char		osr_text[1];
};

/* the names of sys/reason.h by number, as far as a reader of a log is helped by them */
static const char *const reason_names[] = {
	"none", "jetsam", "signal", "code signing", "hang tracer", "test", "dyld", "libxpc", "objc", "exec",
	"springboard", "tcc", "reportcrash", "core animation", "aggregated", "runningboard", "skywalk", "settings",
	"libsystem", "foundation", "watchdog", "metal", "watchkit", "guard", "analytics", "sandbox", "security",
};

static struct os_reason *
reason_alloc(uint32_t namespace, uint64_t code, uint64_t flags, size_t textsize)
{
	struct os_reason *r;
	size_t size = sizeof (*r) + textsize;

	MALLOC(r, struct os_reason *, size, M_TEMP, M_WAITOK | M_ZERO);
	if (r != NULL) {
		r->osr_namespace = namespace;
		r->osr_code = code;
		r->osr_flags = flags;
		r->osr_size = size;
	}
	return (r);
}

/*
 * What cannot be read or is too long is marked in the flags; the end is not prevented by it.
 */
struct os_reason *
build_userspace_exit_reason(uint32_t reason_namespace, uint64_t reason_code, user_addr_t payload, uint32_t payload_size,
    user_addr_t reason_string, uint64_t reason_flags)
{
	struct os_reason *r;
	size_t len = 0;
	int error;

	if (reason_namespace > OS_REASON_MAX_VALID_NAMESPACE)
		reason_namespace = OS_REASON_INVALID;	/* as macOS 27.3.1 does */
	r = reason_alloc(reason_namespace, reason_code,
	    (reason_flags & OS_REASON_FLAG_MASK_ALLOWED_FROM_USER) | OS_REASON_FLAG_FROM_USERSPACE,
	    reason_string != USER_ADDR_NULL ? REASON_TEXT : 0);
	if (r == NULL)
		return (NULL);
	if (reason_string != USER_ADDR_NULL) {
		char *c;

		error = copyinstr(reason_string, r->osr_text, REASON_TEXT, &len);
		if (error == ENAMETOOLONG)
			r->osr_text[REASON_TEXT - 1] = '\0';
		else if (error) {
			r->osr_text[0] = '\0';
			r->osr_flags |= OS_REASON_FLAG_FAILED_DATA_COPYIN;
		}
		/* one line of the log, and no character that moves a terminal */
		for (c = r->osr_text; *c != '\0'; c++)
			if ((unsigned char)*c < ' ' || *c == 0x7f)
				*c = ' ';
	}
	if (payload != USER_ADDR_NULL) {
		if (payload_size == 0)
			r->osr_flags |= OS_REASON_FLAG_BAD_PARAMS;
		else if (payload_size > OS_REASON_BUFFER_MAX_SIZE)
			r->osr_flags |= OS_REASON_FLAG_PAYLOAD_TRUNCATED;
		r->osr_payload = payload_size;
	}
	return (r);
}

static void
reason_print(proc_t p, const char *what, struct os_reason *r)
{
	char number[24];
	const char *name = number;

	if (r->osr_namespace < sizeof (reason_names) / sizeof (reason_names[0]))
		name = reason_names[r->osr_namespace];
	else
		snprintf(number, sizeof (number), "namespace %u", r->osr_namespace);
	printf("%s[%d]: %s, reason: %s, code 0x%llx, flags 0x%llx%s%s\n", p->p_comm, p->p_pid, what, name,
	    r->osr_code, r->osr_flags, r->osr_text[0] ? ": " : "", r->osr_text);
}

void
exit_reason_set(proc_t p, struct os_reason *reason, int signum)
{
	struct os_reason *was;

	if (reason == NULL)
		return;
	reason->osr_signal = signum;
	proc_lock(p);
	if (p->p_lflag & P_LEXIT) {	/* the end has begun, and it has its reason or none */
		was = reason;
	} else {
		was = p->p_exit_reason;
		p->p_exit_reason = reason;
	}
	proc_unlock(p);
	if (was != NULL)
		FREE(was, M_TEMP);
}

/* called by postsig() with the process locked */
void
exit_reason_caught(proc_t p, int signum)
{
	struct os_reason *r = p->p_exit_reason;

	if (r != NULL && r->osr_signal == signum)
		r->osr_signal = 0;
}

/* P_LEXIT is set: nobody else changes the reason any more */
void
exit_reason_log(proc_t p, int status)
{
	struct os_reason *r = p->p_exit_reason;
	char what[32];

	if (r == NULL || !WIFSIGNALED(status) || WTERMSIG(status) != r->osr_signal)
		return;
	snprintf(what, sizeof (what), "ended by signal %d", r->osr_signal);
	reason_print(p, what, r);
}

void
exit_reason_free(proc_t p)
{
	if (p->p_exit_reason != NULL) {
		FREE(p->p_exit_reason, M_TEMP);
		p->p_exit_reason = NULL;
	}
}

/*
 * The process is ended with SIGKILL. A process that names itself does not come back from the call; the flag that says
 * "abort" is its own only.
 */
int
terminate_with_payload(proc_t p, struct terminate_with_payload_args *uap, __unused int32_t *retval)
{
	uint64_t flags = uap->reason_flags;
	proc_t target;

	AUDIT_ARG(pid, uap->pid);
	if (uap->pid <= 0)
		return (EINVAL);
	if ((target = proc_find(uap->pid)) == PROC_NULL)
		return (ESRCH);
	AUDIT_ARG(process, target);
	if (!cansignal(p, kauth_cred_get(), target, SIGKILL, 0)) {
		proc_rele(target);
		return (EPERM);
	}
	if (target != p)
		flags &= ~(uint64_t)OS_REASON_FLAG_ABORT;
	exit_reason_set(target, build_userspace_exit_reason(uap->reason_namespace, uap->reason_code, uap->payload,
	    uap->payload_size, uap->reason_string, flags), SIGKILL);
	psignal(target, SIGKILL);
	proc_rele(target);
	return (0);
}

/*
 * SIGABRT, and not the end itself, so that a debugger sees it. Where the program has caught or held back the signal
 * the call returns 0, and its library goes on with terminate_with_payload.
 */
int
abort_with_payload(proc_t p, struct abort_with_payload_args *uap, __unused void *retval)
{
	exit_reason_set(p, build_userspace_exit_reason(uap->reason_namespace, uap->reason_code, uap->payload,
	    uap->payload_size, uap->reason_string, uap->reason_flags | OS_REASON_FLAG_ABORT), SIGABRT);
	psignal_uthread(current_thread(), SIGABRT);
	return (0);
}

/*
 * A fault the program lives on with: a line of the log. As in xnu-12377 a process has FAULTS_MOST of them.
 */
#define FAULTS_MOST	5

int
os_fault_with_payload(proc_t p, struct os_fault_with_payload_args *uap, __unused int32_t *retval)
{
	struct os_reason *r;

	proc_lock(p);
	if (p->p_user_faults >= FAULTS_MOST) {
		proc_unlock(p);
		return (EQFULL);
	}
	p->p_user_faults++;
	proc_unlock(p);
	r = build_userspace_exit_reason(uap->reason_namespace, uap->reason_code, uap->payload, uap->payload_size,
	    uap->reason_string, uap->reason_flags);
	if (r == NULL)
		return (EBUSY);
	reason_print(p, "goes on after a fault", r);
	FREE(r, M_TEMP);
	return (0);
}

/*
 * The call that broke the guard returns an error, but not to the program: on its way out of the kernel the thread
 * comes to guard_ast(). Called with the locks of the descriptors held, so that nothing is done here but to note it.
 */
void
thread_guard_violation(thread_t thread, mach_exception_code_t code, mach_exception_subcode_t subcode)
{
	struct uthread *ut = get_bsdthread_info(thread);

	if (ut->uu_guard_code == 0) {	/* the first of several is told */
		ut->uu_guard_id = (uint64_t)subcode;
		ut->uu_guard_code = (uint64_t)code;
	}
	act_set_astbsd(thread);
}

void
guard_ast(proc_t p, thread_t thread)
{
	static const char *const what[] = {
		"closed", "duplicated", "taken from close-on-exec", "sent through a socket", "made a port",
		"used with another guard", "written to",
	};
	struct uthread *ut = get_bsdthread_info(thread);
	uint64_t code = ut->uu_guard_code;
	unsigned int flavor = (unsigned int)EXC_GUARD_DECODE_GUARD_FLAVOR(code), n;
	struct os_reason *r;

	ut->uu_guard_code = 0;
	r = reason_alloc(OS_REASON_GUARD, code, 0, 128);
	if (r != NULL) {
		for (n = 0; n < sizeof (what) / sizeof (what[0]) - 1 && (flavor & (1U << n)) == 0; n++)
			continue;
		snprintf(r->osr_text, 128, "guarded descriptor %u was %s, guard 0x%llx",
		    EXC_GUARD_DECODE_GUARD_TARGET(code), what[n], ut->uu_guard_id);
		exit_reason_set(p, r, SIGKILL);
	}
	psignal(p, SIGKILL);
}
