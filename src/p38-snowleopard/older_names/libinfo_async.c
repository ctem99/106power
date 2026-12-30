/*
 * Copyright (c) 1999-2006 Apple Computer, Inc. All rights reserved.
 *
 * @APPLE_LICENSE_HEADER_START@
 * 
 * Portions Copyright (c) 1999 Apple Computer, Inc.  All Rights
 * Reserved.  This file contains Original Code and/or Modifications of
 * Original Code as defined in and that are subject to the Apple Public
 * Source License Version 1.1 (the "License").  You may not use this file
 * except in compliance with the License.  Please obtain a copy of the
 * License at http://www.apple.com/publicsource and read it before using
 * this file.
 * 
 * The Original Code and all software distributed under the License are
 * distributed on an "AS IS" basis, WITHOUT WARRANTY OF ANY KIND, EITHER
 * EXPRESS OR IMPLIED, AND APPLE HEREBY DISCLAIMS ALL SUCH WARRANTIES,
 * INCLUDING WITHOUT LIMITATION, ANY WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE OR NON- INFRINGEMENT.  Please see the
 * License for the specific language governing rights and limitations
 * under the License.
 * 
 * @APPLE_LICENSE_HEADER_END@
 */

/*
 * Questions to the directory service whose answers come later. Libinfo of 10.6 answers its own asynchronous calls in another way; libresolv of
 * 10.5 (dns_async.c) asks for these. The functions are those of Mac OS X 10.5.8's Libinfo, lookup.subproj/lu_utils.c, unchanged but
 * for their debug messages.
 */
#include <errno.h>
#include <mach/mach.h>
#include <pthread.h>
#include <servers/bootstrap.h>
#include <stdlib.h>
#include <string.h>
#include "DSlibinfoMIG.h"
#include "DSlibinfoMIGAsyncReplyServer.h"
#include "DSlibinfoMIG_types.h"
#include "kvbuf.h"

#define MAX_LOOKUP_ATTEMPTS 10

extern mach_port_t _ds_port;
extern int _ds_running(void);
extern boolean_t DSlibinfoMIGAsyncReply_server(mach_msg_header_t *, mach_msg_header_t *);

typedef struct _li_async_request_s
{
	mach_port_t reply_port;
	uint32_t retry;
	uint32_t proc;
	void *context;
	void *callback;
	char request[MAX_MIG_INLINE_DATA];
	mach_msg_type_number_t requestCnt;
	char reply[MAX_MIG_INLINE_DATA];
	mach_msg_type_number_t replyCnt;
	vm_address_t ooreply;
	mach_msg_type_number_t ooreplyCnt;
	security_token_t token;
	struct _li_async_request_s *next;
} _li_async_request_t;

static pthread_mutex_t _li_worklist_lock = PTHREAD_MUTEX_INITIALIZER;
static _li_async_request_t *_li_worklist = NULL;

/* Send an asynchronous query message. */
static kern_return_t
_LI_async_send(_li_async_request_t *r)
{
	mach_msg_return_t status;
	mach_vm_address_t cb;

	if (r == NULL) return KERN_FAILURE;

	if (r->retry == 0) return MIG_SERVER_DIED;
	r->retry--;

	cb = (mach_vm_address_t)(r->callback);
	status = libinfoDSmig_Query_async(_ds_port, r->reply_port, r->proc, r->request, r->requestCnt, cb);

	if (status == MACH_SEND_INVALID_REPLY)
	{
		mach_port_mod_refs(mach_task_self(), r->reply_port, MACH_PORT_RIGHT_RECEIVE, -1);
		r->reply_port = MACH_PORT_NULL;
	}

	return status;
}

static _li_async_request_t *
_LI_worklist_remove(mach_port_t p)
{
	_li_async_request_t *r, *n;

	if (p == MACH_PORT_NULL) return NULL;
	if (_li_worklist == NULL) return NULL;

	pthread_mutex_lock(&_li_worklist_lock);

	if (_li_worklist->reply_port == p)
	{
		r = _li_worklist;
		_li_worklist = r->next;
		pthread_mutex_unlock(&_li_worklist_lock);
		return r;
	}

	for (r = _li_worklist; r != NULL; r = r->next)
	{
		n = r->next;
		if (n == NULL) break;

		if (n->reply_port == p)
		{
			r->next = n->next;
			pthread_mutex_unlock(&_li_worklist_lock);
			return n;
		}
	}

	pthread_mutex_unlock(&_li_worklist_lock);
	return NULL;
}

static _li_async_request_t *
_LI_worklist_find(mach_port_t p)
{
	_li_async_request_t *r;

	if (p == MACH_PORT_NULL) return NULL;
	if (_li_worklist == NULL) return NULL;

	pthread_mutex_lock(&_li_worklist_lock);

	for (r = _li_worklist; r != NULL; r = r->next)
	{
		if (r->reply_port == p)
		{
			pthread_mutex_unlock(&_li_worklist_lock);
			return r;
		}
	}

	pthread_mutex_unlock(&_li_worklist_lock);
	return NULL;
}

static void
_LI_free_request(_li_async_request_t *r)
{
	if (r == NULL) return;

	if (r->reply_port != MACH_PORT_NULL) mach_port_mod_refs(mach_task_self(), r->reply_port, MACH_PORT_RIGHT_RECEIVE, -1);
	r->reply_port = MACH_PORT_NULL;

	free(r);
}

/*
 * This is a callback for DSLibinfoMIGAsyncReplyServer.c
 */
__private_extern__ kern_return_t
libinfoDSmig_do_Response_async(mach_port_t server, char *reply, mach_msg_type_number_t replyCnt, vm_offset_t ooreply, mach_msg_type_number_t ooreplyCnt, mach_vm_address_t callbackAddr, security_token_t servertoken)
{
	_li_async_request_t *r;

	r = _LI_worklist_find(server);

	if (r != NULL)
	{
		r->ooreply = ooreply;
		r->ooreplyCnt = ooreplyCnt;
		if (replyCnt > 0) memcpy(r->reply, reply, replyCnt);
		r->replyCnt = replyCnt;
		r->token = servertoken;
	}
	else if (ooreplyCnt != 0)
	{
		vm_deallocate(mach_task_self(), ooreply, ooreplyCnt);
	}

	return KERN_SUCCESS;
}

/* Receive an asynchronous reply message. */
kern_return_t
LI_async_receive(mach_port_t p, kvarray_t **reply)
{
	kern_return_t status;
	_li_async_request_t *r;
	kvbuf_t *out;
	int flags;

	flags = MACH_RCV_TRAILER_ELEMENTS(MACH_RCV_TRAILER_AUDIT) | MACH_RCV_TRAILER_TYPE(MACH_MSG_TRAILER_FORMAT_0);

	/* use mach_msg_server_once to do the work here */
	status = mach_msg_server_once(DSlibinfoMIGAsyncReply_server, 65536, p, flags);

	if (status != KERN_SUCCESS) return status;

	r = _LI_worklist_remove(p);
	if (r == NULL) return KERN_FAILURE;

	out = (kvbuf_t *)calloc(1, sizeof(kvbuf_t));
	if (out == NULL)
	{
		if (r->ooreplyCnt > 0) vm_deallocate(mach_task_self(), r->ooreply, r->ooreplyCnt);
		return KERN_FAILURE;
	}

	if (r->ooreplyCnt > 0)
	{
		out->datalen = r->ooreplyCnt;
		out->databuf = malloc(r->ooreplyCnt);
		if (out->databuf == NULL)
		{
			free(out);
			*reply = NULL;
			vm_deallocate(mach_task_self(), r->ooreply, r->ooreplyCnt);
			return KERN_FAILURE;
		}

		memcpy(out->databuf, (char *)r->ooreply, r->ooreplyCnt);
		vm_deallocate(mach_task_self(), r->ooreply, r->ooreplyCnt);
	}
	else if (r->replyCnt > 0)
	{
		out->datalen = r->replyCnt;
		out->databuf = malloc(r->replyCnt);
		if (out->databuf == NULL)
		{
			free(out);
			*reply = NULL;
			return KERN_FAILURE;
		}

		memcpy(out->databuf, r->reply, r->replyCnt);
	}

	*reply = kvbuf_decode(out);
	if (*reply == NULL)
	{
		/* DS returned no data */
		free(out->databuf);
		free(out);
	}
	
	_LI_free_request(r);

	return KERN_SUCCESS;
}

static void
_LI_worklist_append(_li_async_request_t *r)
{
	_li_async_request_t *p;

	if (r == NULL) return;

	pthread_mutex_lock(&_li_worklist_lock);

	if (_li_worklist == NULL)
	{
		_li_worklist = r;
		pthread_mutex_unlock(&_li_worklist_lock);
		return;
	}

	for (p = _li_worklist; p->next != NULL; p = p->next);
	p->next = r;

	pthread_mutex_unlock(&_li_worklist_lock);
}

void
LI_async_call_cancel(mach_port_t p, void **context)
{
	_li_async_request_t *req;

	req = _LI_worklist_remove(p);

	if (req != NULL)
	{
		if (context != NULL) *context = req->context;
		_LI_free_request(req);
	}
	else if (p != MACH_PORT_NULL)
	{
		mach_port_mod_refs(mach_task_self(), p, MACH_PORT_RIGHT_RECEIVE, -1);
	}
}

void
lu_async_call_cancel(mach_port_t p)
{
	LI_async_call_cancel(p, NULL);
}

static _li_async_request_t *
_LI_create_request(uint32_t proc, kvbuf_t *query, void *callback, void *context)
{
	_li_async_request_t *r;
	kern_return_t status;
	mach_port_t target;

	if (_ds_running() == 0) return NULL;
	if (query == NULL) return NULL;
	if (query->datalen > MAX_MIG_INLINE_DATA) return NULL;

	r = (_li_async_request_t *)calloc(1, sizeof(_li_async_request_t));
	if (r == NULL) return NULL;

	status = mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &(r->reply_port));
	if (status != KERN_SUCCESS)
	{
		_LI_free_request(r);
		return NULL;
	}

	target = MACH_PORT_NULL;

	/* Request no-senders notification so we can tell when server dies */
	mach_port_request_notification(mach_task_self(), r->reply_port, MACH_NOTIFY_NO_SENDERS, 1, r->reply_port, MACH_MSG_TYPE_MAKE_SEND_ONCE, &target);

	r->retry = MAX_LOOKUP_ATTEMPTS;

	r->context = context;
	r->callback = callback;
	r->proc = proc;

	memcpy(r->request, query->databuf, query->datalen);
	r->requestCnt = query->datalen;

	r->next = NULL;

	return r;
}

kern_return_t
LI_async_start(mach_port_t *p, uint32_t proc, kvbuf_t *query, void *callback, void *context)
{
	_li_async_request_t *r;
	kern_return_t status;
	uint32_t retry;

	if (p == NULL) return KERN_FAILURE;

	*p = MACH_PORT_NULL;

	if (_ds_running() == 0) return KERN_FAILURE;
	if (_ds_port == MACH_PORT_NULL) return KERN_FAILURE;

	/* Make a request struct to keep track */
	r = _LI_create_request(proc, query, callback, context);
	if (r == NULL) return KERN_FAILURE;

	status = MIG_SERVER_DIED;
	for (retry = 0; (status == MIG_SERVER_DIED) && (retry < MAX_LOOKUP_ATTEMPTS); retry++)
	{
		status = _LI_async_send(r);
	}

	if (status != KERN_SUCCESS)
	{
		_LI_free_request(r);
		return status;
	}

	/* Add request to worklist */
	_LI_worklist_append(r);

	*p = r->reply_port;

	return KERN_SUCCESS;
}

kern_return_t
LI_async_send(mach_port_t *p, uint32_t proc, kvbuf_t *query)
{
	return LI_async_start(p, proc, query, NULL, NULL);
}

kern_return_t
LI_async_handle_reply(mach_msg_header_t *msg, kvarray_t **reply, void **callback, void **context)
{
	_li_async_request_t *req;
	kvbuf_t *out;
	kern_return_t status;
	uint32_t retry;
	mig_reply_error_t *bufReply;

	if (msg == NULL) return -1;

	/* If reply status was an error, resend */
	if (msg->msgh_id == MACH_NOTIFY_NO_SENDERS)
	{
		/* if server died */
		req = _LI_worklist_find(msg->msgh_local_port);
		if (req == NULL) return -1;

		status = MIG_SERVER_DIED;
		for (retry = 0; (status == MIG_SERVER_DIED) && (retry < MAX_LOOKUP_ATTEMPTS); retry++)
		{
			/* send message */
			status = _LI_async_send(req);
		}

		if (status != KERN_SUCCESS) return -1;

		return MIG_REPLY_MISMATCH;
	}

	/* need to implement the msg_server_once type code here */
	mach_msg_size_t reply_alloc = round_page(65536 + MAX_TRAILER_SIZE);

	status = vm_allocate(mach_task_self(), (vm_address_t *) &bufReply, reply_alloc, VM_MAKE_TAG(VM_MEMORY_MACH_MSG) | TRUE);
	if (status != KERN_SUCCESS) return status;

	status = DSlibinfoMIGAsyncReply_server(msg, (mach_msg_header_t *)bufReply);

	/* we just destroy the reply, because there isn't one */
	if (bufReply->Head.msgh_bits & MACH_MSGH_BITS_COMPLEX) mach_msg_destroy(&bufReply->Head);

	vm_deallocate(mach_task_self(), (vm_address_t) bufReply, reply_alloc);

	if (status == FALSE) return KERN_FAILURE;

	req = _LI_worklist_remove(msg->msgh_local_port);
	if (req == NULL) return KERN_FAILURE;

	*callback = req->callback;
	*context = req->context;
 
	out = (kvbuf_t *)calloc(1, sizeof(kvbuf_t));
	if (out == NULL)
	{
		if (req->ooreplyCnt > 0) vm_deallocate(mach_task_self(), req->ooreply, req->ooreplyCnt);
		return KERN_FAILURE;
	}

	if (req->ooreplyCnt > 0)
	{
		out->datalen = req->ooreplyCnt;
		out->databuf = malloc(req->ooreplyCnt);
		if (out->databuf == NULL)
		{
			free(out);
			*reply = NULL;
			vm_deallocate(mach_task_self(), req->ooreply, req->ooreplyCnt);
			return KERN_FAILURE;
		}

		memcpy(out->databuf, (char *)req->ooreply, req->ooreplyCnt);
		vm_deallocate(mach_task_self(), req->ooreply, req->ooreplyCnt);
	}
	else if (req->replyCnt > 0)
	{
		out->datalen = req->replyCnt;
		out->databuf = malloc(req->replyCnt);
		if (out->databuf == NULL)
		{
			free(out);
			*reply = NULL;
			return KERN_FAILURE;
		}

		memcpy(out->databuf, req->reply, req->replyCnt);
	}

	*reply = kvbuf_decode(out);
	if (*reply == NULL)
	{
		/* DS returned no data */
		free(out->databuf);
		free(out);
	}
	
	_LI_free_request(req);

	return KERN_SUCCESS;
}

kern_return_t
LI_DSLookupGetProcedureNumber(const char *name, int32_t *procno)
{
	kern_return_t status;
	security_token_t token;
	uint32_t n, len;

	if (name == NULL) return KERN_FAILURE;

	len = strlen(name) + 1;
	if (len == 1) return KERN_FAILURE;

	token.val[0] = -1;
	token.val[1] = -1;

	if (_ds_running() == 0) return KERN_FAILURE;
	if (_ds_port == MACH_PORT_NULL) return KERN_FAILURE;

	status = MIG_SERVER_DIED;
	for (n = 0; (_ds_port != MACH_PORT_NULL) && (status == MIG_SERVER_DIED) && (n < MAX_LOOKUP_ATTEMPTS); n++)
	{
		status = libinfoDSmig_GetProcedureNumber(_ds_port, (char *)name, procno, &token);

		if (status == MACH_SEND_INVALID_DEST)
		{
			mach_port_mod_refs(mach_task_self(), _ds_port, MACH_PORT_RIGHT_SEND, -1);
			status = bootstrap_look_up(bootstrap_port, kDSStdMachDSLookupPortName, &_ds_port);
			if ((status != BOOTSTRAP_SUCCESS) && (status != BOOTSTRAP_UNKNOWN_SERVICE)) _ds_port = MACH_PORT_NULL;
			status = MIG_SERVER_DIED;
		}
	}

	if (status != KERN_SUCCESS)
	{
		return status;
	}

	if (token.val[0] != 0)
	{
		return KERN_FAILURE;
	}

	return status;
}
