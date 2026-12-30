/*
 * /dev/tty.serial: a terminal on the console of OPAL, terminal 0 of the firmware, for a login on the machine's serial line or its service
 * processor's console (/etc/ttys of Mac OS X has the name).  It is beside the kernel's own console, /dev/console (km.c), whose text goes to the
 * same line.  While a program has it open, what is typed on the line comes here; else to /dev/console, with serial=2 or 3 in the boot-args.
 */

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/conf.h>
#include <sys/ioctl.h>
#include <sys/kernel.h>
#include <sys/proc_internal.h>
#include <sys/tty.h>
#include <miscfs/devfs/devfs.h>

/* osfmk/ppc/opal.c, osfmk/console/serial_general.c, osfmk/ppc/opal_events.c */
extern int			opal_console;
extern int			opal_console_put(const char *text, unsigned int length);
extern void			serial_keyboard_active(void);
extern void			(*volatile opal_line_come)(void);

void				serial_tty_init(int count);

struct tty * volatile	serial_tty_line = NULL;				/* The terminal while it is open: km.c gives it what is typed */

#define SERIAL_TTY_AGAIN	(hz / 50)						/* Between two tries of text that OPAL did not take */
#define SERIAL_TTY_TRIES	100								/* Without a character taken: nobody reads the line, and the text is dropped */

static struct tty		*serial_ttys[1];
static int				serial_tries;						/* Under the terminal's lock */

static void				serial_tty_again(void *tp);

/* t_oproc.  The terminal is locked */
static void
serial_tty_start(struct tty *tp)
{
	int		n, taken;

	if (!(tp->t_state & (TS_TIMEOUT | TS_BUSY | TS_TTSTOP)))
		while (tp->t_outq.c_cc > 0) {
			n = ndqb(&tp->t_outq, 0);
			taken = opal_console_put((const char *)tp->t_outq.c_cf, n);
			if (taken < 0) {								/* No session on the line */
				ndflush(&tp->t_outq, tp->t_outq.c_cc);
				break;
			}
			if (taken) {
				ndflush(&tp->t_outq, taken);
				serial_tries = 0;
				serial_keyboard_active();					/* A service processor's console sends while OPAL is polled */
				continue;
			}
			if (serial_tries >= SERIAL_TTY_TRIES) {			/* From here on one try for each text */
				ndflush(&tp->t_outq, tp->t_outq.c_cc);
				break;
			}
			serial_tries++;
			serial_keyboard_active();
			tp->t_state |= TS_TIMEOUT;
			timeout(serial_tty_again, tp, SERIAL_TTY_AGAIN);
			break;
		}
	(*linesw[tp->t_line].l_start)(tp);
}

static void
serial_tty_again(void *arg)
{
	struct tty	*tp = (struct tty *)arg;

	tty_lock(tp);
	tp->t_state &= ~TS_TIMEOUT;
	serial_tty_start(tp);
	tty_unlock(tp);
}

static int
serial_tty_open(dev_t dev, __unused int flags, __unused int type, struct proc *p)
{
	struct tty	*tp = serial_ttys[0];
	int			error;

	if (minor(dev) != 0)
		return ENXIO;

	tty_lock(tp);
	if (!(tp->t_state & TS_ISOPEN)) {
		tp->t_oproc = serial_tty_start;
		tp->t_param = NULL;
		tp->t_dev = dev;
		tp->t_iflag = TTYDEF_IFLAG;
		tp->t_oflag = TTYDEF_OFLAG;
		tp->t_cflag = CREAD | CS8 | CLOCAL;
		tp->t_lflag = TTYDEF_LFLAG;
		tp->t_ispeed = tp->t_ospeed = TTYDEF_SPEED;
		termioschars(&tp->t_termios);
		ttsetwater(tp);
		serial_tries = 0;
	} else if ((tp->t_state & TS_XCLUDE) && proc_suser(p)) {
		tty_unlock(tp);
		return EBUSY;
	}
	tp->t_state |= TS_CARR_ON;								/* The line has no carrier to wait for */
	error = (*linesw[tp->t_line].l_open)(dev, tp);
	if (error == 0)
		serial_tty_line = tp;
	tty_unlock(tp);
	if (error == 0)
		serial_keyboard_active();
	return error;
}

static int
serial_tty_close(__unused dev_t dev, int flags, __unused int type, __unused struct proc *p)
{
	struct tty	*tp = serial_ttys[0];
	int			error;

	tty_lock(tp);
	serial_tty_line = NULL;
	error = (*linesw[tp->t_line].l_close)(tp, flags);
	ttyclose(tp);
	tty_unlock(tp);
	return error;
}

static int
serial_tty_read(__unused dev_t dev, struct uio *uio, int ioflag)
{
	struct tty	*tp = serial_ttys[0];
	int			error;

	tty_lock(tp);
	error = (*linesw[tp->t_line].l_read)(tp, uio, ioflag);
	tty_unlock(tp);
	return error;
}

static int
serial_tty_write(__unused dev_t dev, struct uio *uio, int ioflag)
{
	struct tty	*tp = serial_ttys[0];
	int			error;

	tty_lock(tp);
	error = (*linesw[tp->t_line].l_write)(tp, uio, ioflag);
	tty_unlock(tp);
	return error;
}

static int
serial_tty_ioctl(__unused dev_t dev, u_long command, caddr_t data, int flags, struct proc *p)
{
	struct tty	*tp = serial_ttys[0];
	int			error;

	tty_lock(tp);
	error = (*linesw[tp->t_line].l_ioctl)(tp, command, data, flags, p);
	if (error == ENOTTY)
		error = ttioctl_locked(tp, command, data, flags, p);
	tty_unlock(tp);
	return error;
}

static struct cdevsw	serial_tty_cdevsw = {
	serial_tty_open,
	serial_tty_close,
	serial_tty_read,
	serial_tty_write,
	serial_tty_ioctl,
	(stop_fcn_t *)&nulldev,
	(reset_fcn_t *)&nulldev,
	serial_ttys,
	ttselect,
	eno_mmap,
	eno_strat,
	eno_getc,
	eno_putc,
	D_TTY
};

/* Of pseudo_inits.  A machine without OPAL does not get the device: a job of launchd's can wait for its path */
void
serial_tty_init(__unused int count)
{
	int		major;

	if (!opal_console)
		return;
	serial_ttys[0] = ttymalloc();
	major = cdevsw_add(-1, &serial_tty_cdevsw);
	if (major < 0 || devfs_make_node(makedev(major, 0), DEVFS_CHAR, UID_ROOT, GID_WHEEL, 0600, "tty.serial") == NULL) {
		printf("/dev/tty.serial not made\n");
		return;
	}
	opal_line_come = serial_keyboard_active;
}
