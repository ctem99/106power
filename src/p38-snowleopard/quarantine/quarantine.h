/* Marks of files that came from outside, and of the programs that write them: the interface libSystem gives as _qtn_*.
 * Apple publishes neither its header nor its source. Names, results and the text form are those of Mac OS X 10.6's libSystem. */
#ifndef _QUARANTINE_H_
#define _QUARANTINE_H_

#include <stdint.h>
#include <sys/types.h>
#include <time.h>

/* results: 0, an error number, or one of these */
#define QTN_NOT_QUARANTINED -1
#define QTN_UNAVAILABLE -2

#define QTN_SERIALIZED_DATA_MAX 4096

typedef struct _qtn_file *qtn_file_t;
typedef struct _qtn_proc *qtn_proc_t;

__BEGIN_DECLS
extern const char *qtn_xattr_name __asm("__qtn_xattr_name");
extern const char *qtn_label_name __asm("__qtn_label_name");

#define qtn_error _qtn_error
#define qtn_file_alloc _qtn_file_alloc
#define qtn_file_apply_to_fd _qtn_file_apply_to_fd
#define qtn_file_apply_to_mount_point _qtn_file_apply_to_mount_point
#define qtn_file_apply_to_path _qtn_file_apply_to_path
#define qtn_file_clone _qtn_file_clone
#define qtn_file_free _qtn_file_free
#define qtn_file_get_identifier _qtn_file_get_identifier
#define qtn_file_get_metadata _qtn_file_get_metadata
#define qtn_file_get_metadata_size _qtn_file_get_metadata_size
#define qtn_file_get_timestamp _qtn_file_get_timestamp
#define qtn_file_init _qtn_file_init
#define qtn_file_init_with_data _qtn_file_init_with_data
#define qtn_file_init_with_fd _qtn_file_init_with_fd
#define qtn_file_init_with_mount_point _qtn_file_init_with_mount_point
#define qtn_file_init_with_path _qtn_file_init_with_path
#define qtn_file_set_identifier _qtn_file_set_identifier
#define qtn_file_set_metadata _qtn_file_set_metadata
#define qtn_file_set_timestamp _qtn_file_set_timestamp
#define qtn_file_to_data _qtn_file_to_data
#define qtn_proc_alloc _qtn_proc_alloc
#define qtn_proc_apply_to_self _qtn_proc_apply_to_self
#define qtn_proc_clone _qtn_proc_clone
#define qtn_proc_free _qtn_proc_free
#define qtn_proc_get_identifier _qtn_proc_get_identifier
#define qtn_proc_get_metadata _qtn_proc_get_metadata
#define qtn_proc_get_metadata_size _qtn_proc_get_metadata_size
#define qtn_proc_get_path_exclusion_pattern _qtn_proc_get_path_exclusion_pattern
#define qtn_proc_init _qtn_proc_init
#define qtn_proc_init_with_data _qtn_proc_init_with_data
#define qtn_proc_init_with_self _qtn_proc_init_with_self
#define qtn_proc_set_identifier _qtn_proc_set_identifier
#define qtn_proc_set_metadata _qtn_proc_set_metadata
#define qtn_proc_set_path_exclusion_pattern _qtn_proc_set_path_exclusion_pattern
#define qtn_proc_to_data _qtn_proc_to_data

const char *_qtn_error(int);

qtn_file_t _qtn_file_alloc(void);
void _qtn_file_init(qtn_file_t);
void _qtn_file_free(qtn_file_t);
qtn_file_t _qtn_file_clone(qtn_file_t);
int _qtn_file_init_with_data(qtn_file_t, const void *, size_t);
int _qtn_file_init_with_path(qtn_file_t, const char *);
int _qtn_file_init_with_fd(qtn_file_t, int);
int _qtn_file_init_with_mount_point(qtn_file_t, const char *);
int _qtn_file_to_data(qtn_file_t, char *, size_t *);
int _qtn_file_apply_to_path(qtn_file_t, const char *);
int _qtn_file_apply_to_fd(qtn_file_t, int);
int _qtn_file_apply_to_mount_point(qtn_file_t, const char *);
const char *_qtn_file_get_identifier(qtn_file_t);
int _qtn_file_set_identifier(qtn_file_t, const char *);
time_t _qtn_file_get_timestamp(qtn_file_t);
int _qtn_file_set_timestamp(qtn_file_t, time_t);
const void *_qtn_file_get_metadata(qtn_file_t);
size_t _qtn_file_get_metadata_size(qtn_file_t);
int _qtn_file_set_metadata(qtn_file_t, const void *, size_t);

qtn_proc_t _qtn_proc_alloc(void);
void _qtn_proc_init(qtn_proc_t);
void _qtn_proc_free(qtn_proc_t);
qtn_proc_t _qtn_proc_clone(qtn_proc_t);
int _qtn_proc_init_with_data(qtn_proc_t, const void *, size_t);
int _qtn_proc_init_with_self(qtn_proc_t);
int _qtn_proc_to_data(qtn_proc_t, char *, size_t *);
int _qtn_proc_apply_to_self(qtn_proc_t);
const char *_qtn_proc_get_identifier(qtn_proc_t);
int _qtn_proc_set_identifier(qtn_proc_t, const char *);
const void *_qtn_proc_get_metadata(qtn_proc_t);
size_t _qtn_proc_get_metadata_size(qtn_proc_t);
int _qtn_proc_set_metadata(qtn_proc_t, const void *, size_t);
const char *_qtn_proc_get_path_exclusion_pattern(qtn_proc_t);
int _qtn_proc_set_path_exclusion_pattern(qtn_proc_t, const char *);
__END_DECLS

#endif
