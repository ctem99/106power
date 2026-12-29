/*
 * connectx, disconnectx, sendmsg_x and recvmsg_x under the numbers (447, 448, 481, 480) and with the arguments and
 * answers of xnu-12377.121.6, bsd/kern/uipc_syscalls.c (106power), made of this kernel's calls on sockets: one
 * connection for a socket, and a message after the other within one call.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kernel.h>
#include <sys/filedesc.h>
#include <sys/proc_internal.h>
#include <sys/file_internal.h>
#include <sys/malloc.h>
#include <sys/mbuf.h>
#include <sys/kauth.h>
#include <sys/protosw.h>
#include <sys/domain.h>
#include <sys/socket.h>
#include <sys/socketvar.h>
#include <sys/uio_internal.h>
#include <sys/sysproto.h>
#include <net/if.h>
#include <net/if_var.h>
#include <netinet/in.h>
#include <security/audit/audit.h>
#if CONFIG_MACF_SOCKET_SUBSET
#include <security/mac_framework.h>
#endif

/* bsd/kern/uipc_syscalls.c */
int	getsockaddr(struct socket *so, struct sockaddr **namp, user_addr_t uaddr, size_t len, boolean_t translate_unspec);
int	getsockaddr_s(struct socket *so, struct sockaddr_storage *ss, user_addr_t uaddr, size_t len, boolean_t translate_unspec);
int	connectit(struct socket *so, struct sockaddr *sa, int *begun);
int	sendit(struct proc *p, int s, struct user_msghdr *mp, uio_t uiop, int flags, int32_t *retval);
int	recvit(struct proc *p, int s, struct user_msghdr *mp, uio_t uiop, user_addr_t namelenp, int32_t *retval);

/* bsd/sys/socket.h and socket_private.h of xnu-12377, as a program of either width lays them out */
#define SAE_ASSOCID_ANY	0
#define SAE_ASSOCID_ALL	((uint32_t)(-1))
#define SAE_CONNID_ANY	0
#define MSG_SKIPCFIL	0x100000	/* of the kernel's own; EPERM in xnu-12377, EINVAL in macOS 27.2.1 */

struct user32_sa_endpoints {
	uint32_t	srcif;
	user32_addr_t	srcaddr;
	uint32_t	srcaddrlen;
	user32_addr_t	dstaddr;
	uint32_t	dstaddrlen;
};
struct user64_sa_endpoints {
	uint32_t	srcif, pad1;
	user64_addr_t	srcaddr;
	uint32_t	srcaddrlen, pad2;
	user64_addr_t	dstaddr;
	uint32_t	dstaddrlen, pad3;
};
struct user32_msghdr_x {
	user32_addr_t	msg_name;
	uint32_t	msg_namelen;
	user32_addr_t	msg_iov;
	int32_t		msg_iovlen;
	user32_addr_t	msg_control;
	uint32_t	msg_controllen;
	int32_t		msg_flags;
	user32_size_t	msg_datalen;
};
struct user64_msghdr_x {
	user64_addr_t	msg_name;
	uint32_t	msg_namelen, pad1;
	user64_addr_t	msg_iov;
	int32_t		msg_iovlen, pad2;
	user64_addr_t	msg_control;
	uint32_t	msg_controllen;
	int32_t		msg_flags;
	user64_size_t	msg_datalen;
};

#define SPACE(p)	(IS_64BIT_PROCESS(p) ? UIO_USERSPACE64 : UIO_USERSPACE32)

/* a uio of a program's vector */
static int
uio_of(proc_t p, user_addr_t iov, int count, int rw, uio_t *uiop)
{
	uio_t uio = uio_create(count, 0, SPACE(p), rw);
	int error;

	if (uio == NULL)
		return (ENOBUFS);
	error = copyin_user_iovec_array(iov, SPACE(p), count, uio_iovsaddr(uio));
	if (error == 0) {
		uio_calculateresid(uio);
		if (uio_resid(uio) < 0 || uio_resid(uio) > INT_MAX)
			error = EINVAL;
	}
	if (error)
		uio_free(uio);
	else
		*uiop = uio;
	return (error);
}

/* TCP and UDP over IP of either kind; other protocols know neither connectx nor disconnectx */
static int
so_has_connectx(struct socket *so)
{
	int family = so->so_proto->pr_domain->dom_family;

	return ((family == PF_INET || family == PF_INET6) &&
	    (so->so_proto->pr_protocol == IPPROTO_TCP || so->so_proto->pr_protocol == IPPROTO_UDP));
}

static int
so_bind_interface(struct socket *so, unsigned int index)
{
	struct sockopt sopt;

	if (index > (unsigned int)if_index)
		return (ENXIO);
	/* only IP of version 4 keeps to an interface here (bsd/netinet/ip_output.c) */
	if (so->so_proto->pr_domain->dom_family != PF_INET)
		return (EOPNOTSUPP);
	bzero(&sopt, sizeof (sopt));
	sopt.sopt_dir = SOPT_SET;
	sopt.sopt_p = kernproc;
	sopt.sopt_val = CAST_USER_ADDR_T(&index);
	sopt.sopt_valsize = sizeof (index);
	sopt.sopt_level = IPPROTO_IP;
	sopt.sopt_name = IP_BOUND_IF;
	return (sosetopt(so, &sopt));
}

/*
 * Data is sent when the connection stands. A socket that does not wait has none of it queued by EINPROGRESS, which
 * *len says; there is no fast open, and CONNECT_RESUME_ON_READ_WRITE connects at once.
 */
int
connectx(proc_t p, struct connectx_args *uap, __unused int32_t *retval)
{
	struct sockaddr_storage ss, sd;
	struct sockaddr *src = NULL, *dst = NULL;
	struct user64_sa_endpoints ep;
	struct socket *so;
	uio_t uio = NULL;
	uint32_t cid = SAE_CONNID_ANY;
	user_ssize_t sent = 0;
	int error, error1;
	boolean_t dgram;

	__pthread_testcancel(1);
	AUDIT_ARG(fd, uap->socket);
	if ((error = file_socket(uap->socket, &so)) != 0)
		return (error);
	if (so == NULL) {
		error = EBADF;
		goto out;
	}
	if (uap->endpoints == USER_ADDR_NULL) {
		error = EINVAL;
		goto out;
	}
	if (IS_64BIT_PROCESS(p)) {
		error = copyin(uap->endpoints, &ep, sizeof (ep));
	} else {
		struct user32_sa_endpoints ep32;

		error = copyin(uap->endpoints, &ep32, sizeof (ep32));
		ep.srcif = ep32.srcif;
		ep.srcaddr = ep32.srcaddr;
		ep.srcaddrlen = ep32.srcaddrlen;
		ep.dstaddr = ep32.dstaddr;
		ep.dstaddrlen = ep32.dstaddrlen;
	}
	if (error)
		goto out;

	/* AF_UNSPEC means "no peer" to a socket of datagrams and AF_INET to others */
	dgram = (so->so_type == SOCK_DGRAM);
	if (ep.srcaddr != USER_ADDR_NULL) {
		if (ep.srcaddrlen > sizeof (ss))
			error = getsockaddr(so, &src, ep.srcaddr, ep.srcaddrlen, !dgram);
		else if ((error = getsockaddr_s(so, &ss, ep.srcaddr, ep.srcaddrlen, !dgram)) == 0)
			src = (struct sockaddr *)&ss;
		if (error)
			goto out;
	}
	if (ep.dstaddr == USER_ADDR_NULL) {
		error = EINVAL;
		goto out;
	}
	if (ep.dstaddrlen > sizeof (sd))
		error = getsockaddr(so, &dst, ep.dstaddr, ep.dstaddrlen, !dgram);
	else if ((error = getsockaddr_s(so, &sd, ep.dstaddr, ep.dstaddrlen, !dgram)) == 0)
		dst = (struct sockaddr *)&sd;
	if (error)
		goto out;

	if (uap->iov != USER_ADDR_NULL) {
		if (uap->iovcnt == 0 || uap->iovcnt > UIO_MAXIOV || uap->len == USER_ADDR_NULL) {
			error = EINVAL;
			goto out;
		}
		if ((error = uio_of(p, uap->iov, uap->iovcnt, UIO_WRITE, &uio)) != 0)
			goto out;
	}

	AUDIT_ARG(sockaddr, vfs_context_cwd(vfs_context_current()), dst);
#if CONFIG_MACF_SOCKET_SUBSET
	error = mac_socket_check_connect(kauth_cred_get(), so, dst);
	if (error == 0 && uio != NULL)
		error = mac_socket_check_send(kauth_cred_get(), so, dst);
	if (error)
		goto out;
#endif
	/* what the connection would refuse is refused before the socket is bound */
	if ((so->so_state & SS_NBIO) && (so->so_state & SS_ISCONNECTING))
		error = EALREADY;
	else if ((so->so_options & SO_ACCEPTCONN) || !so_has_connectx(so))
		error = EOPNOTSUPP;
	else if ((so->so_state & (SS_ISCONNECTED | SS_ISCONNECTING)) && (so->so_proto->pr_flags & PR_CONNREQUIRED))
		error = EISCONN;
	if (error == 0 && ep.srcif != 0)
		error = so_bind_interface(so, ep.srcif);
	if (error == 0 && src != NULL)
		error = sobind(so, src);
	if (error == 0) {
		int begun = 0;

		error = connectit(so, dst, &begun);
		if (begun)
			cid = 1;		/* the only one, also when it was refused */
		if (error == 0 && uio != NULL) {
			user_ssize_t len = uio_resid(uio);

			error = so->so_proto->pr_usrreqs->pru_sosend(so, NULL, uio, NULL, NULL, 0);
			if (error == 0 || error == EWOULDBLOCK)
				sent = len - uio_resid(uio);
			else if (dgram)
				(void) sodisconnect(so);
			if (error == EWOULDBLOCK)
				error = dgram ? 0 : EINPROGRESS;
		}
	}
	if (error == ERESTART)
		error = EINTR;

	/* told with an error as well; the error of the connection counts more */
	if (uap->len != USER_ADDR_NULL) {
		if (IS_64BIT_PROCESS(p)) {
			user64_size_t len = sent;

			error1 = copyout(&len, uap->len, sizeof (len));
		} else {
			user32_size_t len = sent;

			error1 = copyout(&len, uap->len, sizeof (len));
		}
		if (error == 0)
			error = error1;
	}
	if (uap->connid != USER_ADDR_NULL) {
		error1 = copyout(&cid, uap->connid, sizeof (cid));
		if (error == 0)
			error = error1;
	}
out:
	file_drop(uap->socket);
	if (uio != NULL)
		uio_free(uio);
	if (src != NULL && src != (struct sockaddr *)&ss)
		FREE(src, M_SONAME);
	if (dst != NULL && dst != (struct sockaddr *)&sd)
		FREE(dst, M_SONAME);
	return (error);
}

int
disconnectx(__unused proc_t p, struct disconnectx_args *uap, __unused int32_t *retval)
{
	struct socket *so;
	int error;

	__pthread_testcancel(1);
	AUDIT_ARG(fd, uap->s);
	if ((error = file_socket(uap->s, &so)) != 0)
		return (error);
	if (so == NULL)
		error = EBADF;
	else if (!so_has_connectx(so))
		error = EOPNOTSUPP;
	else if (uap->aid != SAE_ASSOCID_ANY && uap->aid != SAE_ASSOCID_ALL)
		error = EINVAL;
	else {
		error = sodisconnect(so);
		/* TCP takes the call without a connection, UDP does not */
		if (error == ENOTCONN && so->so_type == SOCK_STREAM)
			error = 0;
	}
	file_drop(uap->s);
	return (error);
}

/* one header of the array, and the uio of its vector */
static int
msghdr_x_in(proc_t p, user_addr_t msgp, u_int i, int rw, struct user_msghdr *mp, uio_t *uiop)
{
	int error;

	bzero(mp, sizeof (*mp));
	if (IS_64BIT_PROCESS(p)) {
		struct user64_msghdr_x m;

		if ((error = copyin(msgp + i * sizeof (m), &m, sizeof (m))) != 0)
			return (error);
		mp->msg_name = m.msg_name;
		mp->msg_namelen = m.msg_namelen;
		mp->msg_iov = m.msg_iov;
		mp->msg_iovlen = m.msg_iovlen;
		mp->msg_control = m.msg_control;
		mp->msg_controllen = m.msg_controllen;
	} else {
		struct user32_msghdr_x m;

		if ((error = copyin(msgp + i * sizeof (m), &m, sizeof (m))) != 0)
			return (error);
		mp->msg_name = m.msg_name;
		mp->msg_namelen = m.msg_namelen;
		mp->msg_iov = m.msg_iov;
		mp->msg_iovlen = m.msg_iovlen;
		mp->msg_control = m.msg_control;
		mp->msg_controllen = m.msg_controllen;
	}
	if (mp->msg_iovlen <= 0 || mp->msg_iovlen > UIO_MAXIOV)
		return (EMSGSIZE);
	return (uio_of(p, mp->msg_iov, mp->msg_iovlen, rw, uiop));
}

/*
 * Messages one after the other; the number of those sent is the answer, and an error that says "later" or "too long"
 * is told only where none was sent.
 */
int
sendmsg_x(proc_t p, struct sendmsg_x_args *uap, user_ssize_t *retval)
{
	struct user_msghdr um;
	struct socket *so;
	uio_t uio;
	u_int i;
	int32_t len;
	int error = 0;

	__pthread_testcancel(1);
	AUDIT_ARG(fd, uap->s);
	if (uap->flags & MSG_SKIPCFIL)
		return (EINVAL);
	for (i = 0; i < uap->cnt; i++) {
		if ((error = msghdr_x_in(p, uap->msgp, i, UIO_WRITE, &um, &uio)) != 0)
			break;
		error = sendit(p, uap->s, &um, uio, uap->flags, &len);
		uio_free(uio);
		if (error)
			break;
	}
	if (uap->cnt == 0) {	/* the descriptor is looked at all the same */
		if ((error = file_socket(uap->s, &so)) != 0)
			return (error);
		file_drop(uap->s);
	}
	if (error && i != 0 && (error == ERESTART || error == EINTR || error == EWOULDBLOCK || error == ENOBUFS ||
	    error == EMSGSIZE))
		error = 0;
	if (error == 0)
		*retval = i;
	return (error);
}

/*
 * The first message is waited for, unless the socket or the flags say otherwise; then what is there is taken.
 */
int
recvmsg_x(proc_t p, struct recvmsg_x_args *uap, user_ssize_t *retval)
{
	struct user_msghdr um;
	struct socket *so;
	uio_t uio;
	u_int i, cnt = uap->cnt;
	int32_t len;
	int error;

	__pthread_testcancel(1);
	AUDIT_ARG(fd, uap->s);
	if ((error = file_socket(uap->s, &so)) != 0)
		return (error);
	file_drop(uap->s);
	if (cnt == 0 || cnt > UIO_MAXIOV || (uap->flags & ~(MSG_DONTWAIT | MSG_NBIO)) != 0)
		return (EINVAL);
	for (i = 0; i < cnt; i++) {
		if ((error = msghdr_x_in(p, uap->msgp, i, UIO_READ, &um, &uio)) != 0)
			break;
		um.msg_flags = uap->flags | (i != 0 ? MSG_DONTWAIT : 0);
		error = recvit(p, uap->s, &um, uio, USER_ADDR_NULL, &len);
		uio_free(uio);
		if (error)
			break;
		/* later xnu does not tell here that a message was cut (MSG_TRUNC): msg_datalen is what was given */
		um.msg_flags &= ~(MSG_DONTWAIT | MSG_NBIO | MSG_TRUNC);
		if (IS_64BIT_PROCESS(p)) {
			user_addr_t to = uap->msgp + i * sizeof (struct user64_msghdr_x);
			struct user64_msghdr_x m;

			if ((error = copyin(to, &m, sizeof (m))) != 0)
				break;
			m.msg_namelen = um.msg_namelen;
			m.msg_controllen = um.msg_controllen;
			m.msg_flags = um.msg_flags;
			m.msg_datalen = len;
			error = copyout(&m, to, sizeof (m));
		} else {
			user_addr_t to = uap->msgp + i * sizeof (struct user32_msghdr_x);
			struct user32_msghdr_x m;

			if ((error = copyin(to, &m, sizeof (m))) != 0)
				break;
			m.msg_namelen = um.msg_namelen;
			m.msg_controllen = um.msg_controllen;
			m.msg_flags = um.msg_flags;
			m.msg_datalen = len;
			error = copyout(&m, to, sizeof (m));
		}
		if (error)
			break;
	}
	if (error && i != 0 && (error == ERESTART || error == EINTR || error == EWOULDBLOCK))
		error = 0;
	if (error == 0)
		*retval = i;
	return (error);
}
