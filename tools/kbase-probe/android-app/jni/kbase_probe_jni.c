/* SPDX-License-Identifier: MIT */
/*
 * JNI bridge for PANVK-G720 kbase-probe Android APK.
 * Captures stdout from kbase_probe_run() via a pipe so the full hardware report
 * is displayed in-app, copyable/shareable, and echoed to logcat.
 */

#include <android/log.h>
#include <errno.h>
#include <jni.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define KBASE_PROBE_NO_MAIN
#include "../../kbase_probe.c"

#define LOG_TAG "PanVKG720Probe"

struct pipe_reader_ctx {
	int read_fd;
	char *buf;
	size_t len;
	size_t cap;
};

static void *pipe_reader_thread(void *arg)
{
	struct pipe_reader_ctx *ctx = (struct pipe_reader_ctx *)arg;
	char tmp[4096];
	ssize_t n;

	while ((n = read(ctx->read_fd, tmp, sizeof(tmp))) > 0) {
		if (ctx->len + (size_t)n + 1 > ctx->cap) {
			size_t new_cap = ctx->cap ? ctx->cap * 2 : 16384;
			while (new_cap < ctx->len + (size_t)n + 1)
				new_cap *= 2;
			char *nb = (char *)realloc(ctx->buf, new_cap);
			if (!nb)
				break;
			ctx->buf = nb;
			ctx->cap = new_cap;
		}
		memcpy(ctx->buf + ctx->len, tmp, (size_t)n);
		ctx->len += (size_t)n;
		ctx->buf[ctx->len] = '\0';
	}
	return NULL;
}

static void log_multiline(const char *text)
{
	if (!text)
		return;
	const char *p = text;
	while (*p) {
		const char *nl = strchr(p, '\n');
		if (nl) {
			__android_log_print(ANDROID_LOG_INFO, LOG_TAG, "%.*s",
			                    (int)(nl - p), p);
			p = nl + 1;
		} else {
			__android_log_print(ANDROID_LOG_INFO, LOG_TAG, "%s", p);
			break;
		}
	}
}

JNIEXPORT jstring JNICALL
Java_dev_panvkg720_probe_MainActivity_runNativeProbe(JNIEnv *env, jobject thiz)
{
	(void)thiz;

	int pipefd[2];
	if (pipe(pipefd) != 0) {
		char errbuf[128];
		snprintf(errbuf, sizeof(errbuf), "pipe() failed: %d (%s)\n",
		         errno, strerror(errno));
		return (*env)->NewStringUTF(env, errbuf);
	}

	fflush(stdout);
	int saved_stdout = dup(STDOUT_FILENO);
	if (saved_stdout < 0 || dup2(pipefd[1], STDOUT_FILENO) < 0) {
		close(pipefd[0]);
		close(pipefd[1]);
		if (saved_stdout >= 0)
			close(saved_stdout);
		return (*env)->NewStringUTF(env, "Failed to redirect stdout for probe.\n");
	}
	close(pipefd[1]);

	struct pipe_reader_ctx ctx = {
		.read_fd = pipefd[0],
		.buf = (char *)calloc(1, 16384),
		.len = 0,
		.cap = 16384,
	};

	pthread_t tid;
	int thr_ok = (pthread_create(&tid, NULL, pipe_reader_thread, &ctx) == 0);

	(void)kbase_probe_run();
	fflush(stdout);

	dup2(saved_stdout, STDOUT_FILENO);
	close(saved_stdout);

	if (thr_ok)
		pthread_join(tid, NULL);
	close(pipefd[0]);

	const char *out = ctx.buf ? ctx.buf : "Empty probe output.\n";
	log_multiline(out);

	jstring result = (*env)->NewStringUTF(env, out);
	free(ctx.buf);
	return result;
}
