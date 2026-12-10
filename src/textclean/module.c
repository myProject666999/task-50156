#define PY_SSIZE_T_CLEAN
#include <Python.h>
#include <pthread.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <sys/stat.h>

#include "clean.h"

/* ================================================================== *
 * Input handling
 *
 * bytes / bytearray / contiguous memoryview are read directly through a
 * SIMPLE buffer (zero copy). A non-contiguous memoryview is linearized once
 * via PyMemoryView_GetContiguous. Inputs are only ever read, never written,
 * so a caller's bytearray is provably untouched.
 * ================================================================== */
typedef struct {
    Py_buffer     view;
    int           has_view;
    const uint8_t *ptr;
    Py_ssize_t    len;
    PyObject      *linear;
} tc_input;

static int tc_input_init(tc_input *in, PyObject *obj) {
    memset(in, 0, sizeof(*in));
    if (PyObject_GetBuffer(obj, &in->view, PyBUF_SIMPLE) == 0) {
        in->has_view = 1;
        in->ptr = (const uint8_t *)in->view.buf;
        in->len = in->view.len;
        return 0;
    }
    PyErr_Clear();
    in->linear = PyMemoryView_GetContiguous(obj, PyBUF_READ, 'C');
    if (!in->linear)
        return -1;
    if (PyObject_GetBuffer(in->linear, &in->view, PyBUF_SIMPLE) < 0) {
        Py_CLEAR(in->linear);
        return -1;
    }
    in->has_view = 1;
    in->ptr = (const uint8_t *)in->view.buf;
    in->len = in->view.len;
    return 0;
}

static void tc_input_drop(tc_input *in) {
    if (in->has_view)
        PyBuffer_Release(&in->view);
    Py_XDECREF(in->linear);
}

/* ================================================================== *
 * Worker pool
 *
 * A fixed set of persistent pthreads. A batch is described by an array of
 * tc_job; worker threads claim jobs by index, so output order is always the
 * input order regardless of worker count. call_mu serializes concurrent
 * batches on the same pool, while single-item clean() never touches the pool
 * and therefore runs fully in parallel across threads.
 * ================================================================== */
#define TC_MAX_WORKERS 16

typedef struct job {
    const uint8_t *ptr;
    Py_ssize_t     len;
    uint8_t       *out;
    size_t         out_n;
} tc_job;

typedef struct {
    PyObject_HEAD
    int             workers;
    int             nthreads;
    int             started;
    int             stop;
    pthread_t       threads[TC_MAX_WORKERS];
    pthread_mutex_t mu;
    pthread_cond_t  work_cv;
    pthread_cond_t  done_cv;
    pthread_mutex_t call_mu;     /* serializes concurrent batches */
    tc_job         *jobs;
    size_t          njobs;
    size_t          next_index;
    size_t          done_count;
} CleanerObject;

static void *worker_main(void *arg) {
    CleanerObject *cl = (CleanerObject *)arg;
    pthread_mutex_lock(&cl->mu);
    for (;;) {
        while (cl->next_index >= cl->njobs && !cl->stop)
            pthread_cond_wait(&cl->work_cv, &cl->mu);
        if (cl->stop)
            break;
        size_t idx = cl->next_index++;
        pthread_mutex_unlock(&cl->mu);

        tc_ctx c;
        tc_ctx_init(&c);
        tc_ctx_feed(&c, cl->jobs[idx].ptr, (size_t)cl->jobs[idx].len);
        tc_ctx_finish(&c);
        cl->jobs[idx].out = c.out.p;   /* transfer ownership */
        cl->jobs[idx].out_n = c.out.n;
        c.out.p = NULL; c.out.n = c.out.cap = 0;
        tc_ctx_free(&c);

        pthread_mutex_lock(&cl->mu);
        cl->done_count++;
        if (cl->done_count == cl->njobs)
            pthread_cond_signal(&cl->done_cv);
    }
    pthread_mutex_unlock(&cl->mu);
    return NULL;
}

static int pool_start(CleanerObject *cl) {
    if (cl->started)
        return 0;
    cl->next_index = cl->done_count = 0;
    cl->stop = 0;
    cl->njobs = 0;
    int created = 0;
    for (; created < cl->nthreads; created++) {
        if (pthread_create(&cl->threads[created], NULL, worker_main, cl) != 0)
            break;
    }
    cl->nthreads = created;
    cl->started = 1;
    if (created == 0) {
        cl->started = 0;
        PyErr_SetString(PyExc_RuntimeError, "pthread_create failed");
        return -1;
    }
    return 0;
}

static void pool_stop(CleanerObject *cl) {
    if (!cl->started)
        return;
    pthread_mutex_lock(&cl->mu);
    cl->stop = 1;
    pthread_cond_broadcast(&cl->work_cv);
    pthread_mutex_unlock(&cl->mu);
    for (int i = 0; i < cl->nthreads; i++)
        pthread_join(cl->threads[i], NULL);
    cl->started = 0;
}

/* GIL must be released around this call. */
static void pool_run(CleanerObject *cl, tc_job *jobs, size_t njobs) {
    pthread_mutex_lock(&cl->mu);
    cl->jobs = jobs;
    cl->njobs = njobs;
    cl->next_index = 0;
    cl->done_count = 0;
    pthread_cond_broadcast(&cl->work_cv);
    while (cl->done_count < njobs)
        pthread_cond_wait(&cl->done_cv, &cl->mu);
    pthread_mutex_unlock(&cl->mu);
}

static int resolve_workers(int requested) {
    if (requested <= 0) {
        long cpu = sysconf(_SC_NPROCESSORS_ONLN);
        requested = cpu > 0 ? (int)cpu : 1;
    }
    if (requested < 1) requested = 1;
    if (requested > TC_MAX_WORKERS) requested = TC_MAX_WORKERS;
    return requested;
}

static PyObject *Cleaner_new(PyTypeObject *type, PyObject *a, PyObject *kw) {
    static char *kwlist[] = {"workers", NULL};
    int workers = 0;
    if (!PyArg_ParseTupleAndKeywords(a, kw, "|i", kwlist, &workers))
        return NULL;
    CleanerObject *o = (CleanerObject *)type->tp_alloc(type, 0);
    if (!o)
        return NULL;
    o->workers = resolve_workers(workers);
    o->nthreads = o->workers;
    pthread_mutex_init(&o->mu, NULL);
    pthread_cond_init(&o->work_cv, NULL);
    pthread_cond_init(&o->done_cv, NULL);
    pthread_mutex_init(&o->call_mu, NULL);
    return (PyObject *)o;
}

static void Cleaner_dealloc(CleanerObject *o) {
    pool_stop(o);
    pthread_mutex_destroy(&o->mu);
    pthread_cond_destroy(&o->work_cv);
    pthread_cond_destroy(&o->done_cv);
    pthread_mutex_destroy(&o->call_mu);
    Py_TYPE(o)->tp_free(o);
}

/* ---- single item: no shared mutable state, parallel across threads ---- */
static PyObject *clean_core(const uint8_t *ptr, Py_ssize_t len) {
    tc_ctx c;
    tc_ctx_init(&c);
    Py_BEGIN_ALLOW_THREADS
    tc_ctx_feed(&c, ptr, (size_t)len);
    tc_ctx_finish(&c);
    Py_END_ALLOW_THREADS
    PyObject *r = PyBytes_FromStringAndSize((const char *)c.out.p,
                                            (Py_ssize_t)c.out.n);
    tc_ctx_free(&c);
    return r;
}

static PyObject *Cleaner_clean(CleanerObject *o, PyObject *const *args,
                               Py_ssize_t nargs) {
    if (nargs != 1) {
        PyErr_SetString(PyExc_TypeError, "clean(data) takes one arg");
        return NULL;
    }
    tc_input in;
    if (tc_input_init(&in, args[0]) < 0) {
        PyErr_SetString(PyExc_TypeError, "data must be bytes-like");
        return NULL;
    }
    PyObject *r = clean_core(in.ptr, in.len);
    tc_input_drop(&in);
    return r;
}

/* ---- batch ---- */
static PyObject *run_batch(CleanerObject *cl, PyObject *seq) {
    Py_ssize_t n = PySequence_Fast_GET_SIZE(seq);
    if (n == 0)
        return PyList_New(0);

    tc_input *inputs = (tc_input *)PyMem_Calloc((size_t)n, sizeof(tc_input));
    tc_job   *jobs = (tc_job *)PyMem_Calloc((size_t)n, sizeof(tc_job));
    if (!inputs || !jobs) {
        PyMem_Free(inputs); PyMem_Free(jobs);
        return PyErr_NoMemory();
    }
    for (Py_ssize_t i = 0; i < n; i++) {
        if (tc_input_init(&inputs[i], PySequence_Fast_GET_ITEM(seq, i)) < 0) {
            for (Py_ssize_t j = 0; j < i; j++)
                tc_input_drop(&inputs[j]);
            PyMem_Free(inputs); PyMem_Free(jobs);
            PyErr_SetString(PyExc_TypeError, "items must be bytes-like");
            return NULL;
        }
        jobs[i].ptr = inputs[i].ptr;
        jobs[i].len = inputs[i].len;
        jobs[i].out = NULL;
    }

    int parallel = cl->nthreads > 1 && n >= 2;
    if (parallel) {
        /* serialize concurrent batches sharing this pool */
        pthread_mutex_lock(&cl->call_mu);
        if (pool_start(cl) == 0) {
            Py_BEGIN_ALLOW_THREADS
            pool_run(cl, jobs, (size_t)n);
            Py_END_ALLOW_THREADS
        }
        pthread_mutex_unlock(&cl->call_mu);
        if (!cl->started)
            goto fail;
    } else {
        for (Py_ssize_t i = 0; i < n; i++) {
            tc_ctx c;
            tc_ctx_init(&c);
            tc_ctx_feed(&c, jobs[i].ptr, (size_t)jobs[i].len);
            tc_ctx_finish(&c);
            jobs[i].out = c.out.p; c.out.p = NULL;
            jobs[i].out_n = c.out.n;
            tc_ctx_free(&c);
        }
    }

    PyObject *out = PyList_New(n);
    if (!out)
        goto fail;
    for (Py_ssize_t i = 0; i < n; i++) {
        PyObject *b = PyBytes_FromStringAndSize((char *)jobs[i].out,
                                                (Py_ssize_t)jobs[i].out_n);
        free(jobs[i].out);
        jobs[i].out = NULL;
        if (!b) {
            Py_DECREF(out);
            goto fail;
        }
        PyList_SET_ITEM(out, i, b);
    }
    for (Py_ssize_t i = 0; i < n; i++)
        tc_input_drop(&inputs[i]);
    PyMem_Free(inputs);
    PyMem_Free(jobs);
    return out;

fail:
    for (Py_ssize_t i = 0; i < n; i++)
        free(jobs[i].out);
    for (Py_ssize_t i = 0; i < n; i++)
        tc_input_drop(&inputs[i]);
    PyMem_Free(inputs);
    PyMem_Free(jobs);
    return NULL;
}

static PyObject *Cleaner_clean_batch(CleanerObject *o, PyObject *arg) {
    PyObject *seq = PySequence_Fast(arg, "items must be an iterable");
    if (!seq)
        return NULL;
    PyObject *r = run_batch(o, seq);
    Py_DECREF(seq);
    return r;
}

static PyMethodDef Cleaner_methods[] = {
    {"clean", (PyCFunction)Cleaner_clean, METH_FASTCALL, NULL},
    {"clean_batch", (PyCFunction)Cleaner_clean_batch, METH_O, NULL},
    {NULL},
};

static PyTypeObject CleanerType = {
    PyVarObject_HEAD_INIT(NULL, 0)
    .tp_name = "textclean.Cleaner",
    .tp_basicsize = sizeof(CleanerObject),
    .tp_flags = Py_TPFLAGS_DEFAULT,
    .tp_new = Cleaner_new,
    .tp_dealloc = (destructor)Cleaner_dealloc,
    .tp_methods = Cleaner_methods,
    .tp_doc = "Thread-safe reusable cleaner with a fixed worker pool.",
};

/* module-level pool cache, one per worker count (created lazily under GIL) */
static CleanerObject *pool_cache[TC_MAX_WORKERS + 1];

static CleanerObject *get_cached_pool(int w) {
    CleanerObject *cl = pool_cache[w];
    if (cl)
        return cl;
    cl = (CleanerObject *)CleanerType.tp_alloc(&CleanerType, 0);
    if (!cl)
        return NULL;
    cl->workers = w;
    cl->nthreads = w;
    pthread_mutex_init(&cl->mu, NULL);
    pthread_cond_init(&cl->work_cv, NULL);
    pthread_cond_init(&cl->done_cv, NULL);
    pthread_mutex_init(&cl->call_mu, NULL);
    pool_cache[w] = cl;
    return cl;
}

/* ================================================================== *
 * Module-level single entry
 * ================================================================== */
static PyObject *py_clean(PyObject *self, PyObject *const *args,
                          Py_ssize_t nargs) {
    if (nargs != 1) {
        PyErr_SetString(PyExc_TypeError, "clean(data) takes exactly one arg");
        return NULL;
    }
    tc_input in;
    if (tc_input_init(&in, args[0]) < 0) {
        PyErr_SetString(PyExc_TypeError,
                        "data must be bytes, bytearray or memoryview");
        return NULL;
    }
    PyObject *r = clean_core(in.ptr, in.len);
    tc_input_drop(&in);
    return r;
}

static PyObject *py_clean_batch(PyObject *self, PyObject *args,
                                PyObject *kwargs) {
    static char *kwlist[] = {"items", "workers", NULL};
    PyObject *items;
    int workers = 0;
    if (!PyArg_ParseTupleAndKeywords(args, kwargs, "O|i", kwlist,
                                     &items, &workers))
        return NULL;
    int w = resolve_workers(workers);
    CleanerObject *cl = get_cached_pool(w);
    if (!cl)
        return NULL;
    PyObject *seq = PySequence_Fast(items, "items must be an iterable");
    if (!seq)
        return NULL;
    PyObject *r = run_batch(cl, seq);
    Py_DECREF(seq);
    return r;
}

/* ================================================================== *
 * Chunker
 * ================================================================== */
typedef struct {
    PyObject_HEAD
    tc_ctx ctx;
} ChunkerObject;

static PyObject *Chunker_new(PyTypeObject *type, PyObject *a, PyObject *kw) {
    ChunkerObject *o = (ChunkerObject *)type->tp_alloc(type, 0);
    if (o)
        tc_ctx_init(&o->ctx);
    return (PyObject *)o;
}

static void Chunker_dealloc(ChunkerObject *o) {
    tc_ctx_free(&o->ctx);
    Py_TYPE(o)->tp_free(o);
}

static PyObject *Chunker_feed(ChunkerObject *o, PyObject *const *args,
                              Py_ssize_t nargs) {
    if (nargs != 1) {
        PyErr_SetString(PyExc_TypeError, "feed(data) takes one arg");
        return NULL;
    }
    tc_input in;
    if (tc_input_init(&in, args[0]) < 0) {
        PyErr_SetString(PyExc_TypeError, "data must be bytes-like");
        return NULL;
    }
    Py_BEGIN_ALLOW_THREADS
    tc_ctx_feed(&o->ctx, in.ptr, (size_t)in.len);
    Py_END_ALLOW_THREADS
    tc_input_drop(&in);
    Py_RETURN_NONE;
}

static PyObject *Chunker_finish(ChunkerObject *o, PyObject *arg) {
    Py_BEGIN_ALLOW_THREADS
    tc_ctx_finish(&o->ctx);
    Py_END_ALLOW_THREADS
    PyObject *r = PyBytes_FromStringAndSize((const char *)o->ctx.out.p,
                                            (Py_ssize_t)o->ctx.out.n);
    tc_ctx_reset(&o->ctx);   /* reusable for a fresh stream */
    return r;
}

static PyMethodDef Chunker_methods[] = {
    {"feed", (PyCFunction)Chunker_feed, METH_FASTCALL, NULL},
    {"finish", (PyCFunction)Chunker_finish, METH_NOARGS, NULL},
    {NULL},
};

static PyTypeObject ChunkerType = {
    PyVarObject_HEAD_INIT(NULL, 0)
    .tp_name = "textclean.Chunker",
    .tp_basicsize = sizeof(ChunkerObject),
    .tp_flags = Py_TPFLAGS_DEFAULT,
    .tp_new = Chunker_new,
    .tp_dealloc = (destructor)Chunker_dealloc,
    .tp_methods = Chunker_methods,
    .tp_doc = "Stateful chunked cleaning; feed() arbitrary pieces, finish().",
};

/* ================================================================== *
 * File entry: deterministic segmentation + temp file + fsync + rename
 *
 * Segments are cut only at a boundary where both neighbouring bytes are
 * ASCII, so every segment is a sequence of complete UTF-8 sequences and
 * complete combining/Hangul runs. Concatenated results are therefore
 * identical for any worker count 1..16 and across repeated runs, while a
 * crash leaves only the temp file (never a partial file at out_path).
 * ================================================================== */
static int write_all(int fd, const uint8_t *p, size_t n) {
    size_t off = 0;
    while (off < n) {
        ssize_t k = write(fd, p + off, n - off);
        if (k < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        off += (size_t)k;
    }
    return 0;
}

static PyObject *py_clean_file(PyObject *self, PyObject *args,
                               PyObject *kwargs) {
    static char *kwlist[] = {"in_path", "out_path", "workers", NULL};
    const char *inpath, *outpath;
    int workers = 0;
    if (!PyArg_ParseTupleAndKeywords(args, kwargs, "ss|i", kwlist,
                                     &inpath, &outpath, &workers))
        return NULL;

    int fd = open(inpath, O_RDONLY);
    if (fd < 0)
        return PyErr_SetFromErrnoWithFilename(PyExc_OSError, inpath);
    struct stat st;
    if (fstat(fd, &st) != 0) {
        close(fd);
        return PyErr_SetFromErrnoWithFilename(PyExc_OSError, inpath);
    }
    size_t total = (size_t)st.st_size;
    uint8_t *data = NULL;
    if (total) {
        data = (uint8_t *)malloc(total);
        if (!data) { close(fd); return PyErr_NoMemory(); }
        size_t off = 0;
        while (off < total) {
            ssize_t k = read(fd, data + off, total - off);
            if (k < 0 && errno == EINTR) continue;
            if (k <= 0) {
                free(data); close(fd);
                PyErr_SetString(PyExc_OSError, "short read");
                return NULL;
            }
            off += (size_t)k;
        }
    }
    close(fd);

    int w = resolve_workers(workers);
    size_t bounds[TC_MAX_WORKERS + 1];
    int seg = 1;
    bounds[0] = 0;
    if (w > 1 && total > (1u << 20)) {
        size_t want = (size_t)w;
        for (size_t s = 1; s < want; s++) {
            size_t approx = total * s / want;
            size_t cut = approx;
            while (cut < total &&
                   !(data[cut] < 0x80 && data[cut - 1] < 0x80))
                cut++;
            if (cut >= total || cut <= bounds[seg - 1])
                break;
            bounds[seg++] = cut;
        }
    }
    bounds[seg] = total;

    tc_job jobs[TC_MAX_WORKERS];
    memset(jobs, 0, sizeof(jobs));
    for (int s = 0; s < seg; s++) {
        jobs[s].ptr = data + bounds[s];
        jobs[s].len = (Py_ssize_t)(bounds[s + 1] - bounds[s]);
    }

    if (seg > 1) {
        CleanerObject *cl = get_cached_pool(seg);
        if (cl) {
            pthread_mutex_lock(&cl->call_mu);
            if (pool_start(cl) == 0) {
                Py_BEGIN_ALLOW_THREADS
                pool_run(cl, jobs, (size_t)seg);
                Py_END_ALLOW_THREADS
            }
            pthread_mutex_unlock(&cl->call_mu);
        }
        /* any segment not produced (pool failure) -> sequential fallback */
        for (int s = 0; s < seg; s++) {
            if (jobs[s].out)
                continue;
            tc_ctx c;
            tc_ctx_init(&c);
            tc_ctx_feed(&c, jobs[s].ptr, (size_t)jobs[s].len);
            tc_ctx_finish(&c);
            jobs[s].out = c.out.p; c.out.p = NULL;
            jobs[s].out_n = c.out.n;
            tc_ctx_free(&c);
        }
    } else {
        tc_ctx c;
        tc_ctx_init(&c);
        tc_ctx_feed(&c, jobs[0].ptr, (size_t)jobs[0].len);
        tc_ctx_finish(&c);
        jobs[0].out = c.out.p; c.out.p = NULL;
        jobs[0].out_n = c.out.n;
        tc_ctx_free(&c);
    }

    char tmppath[4096];
    int n = snprintf(tmppath, sizeof(tmppath), "%s.tctmp.%d", outpath,
                     (int)getpid());
    if (n <= 0 || n >= (int)sizeof(tmppath)) {
        for (int s = 0; s < seg; s++) free(jobs[s].out);
        free(data);
        PyErr_SetString(PyExc_OSError, "output path too long");
        return NULL;
    }
    int ofd = open(tmppath, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (ofd < 0) {
        int e = errno;
        for (int s = 0; s < seg; s++) free(jobs[s].out);
        free(data);
        errno = e;
        return PyErr_SetFromErrnoWithFilename(PyExc_OSError, tmppath);
    }
    int rc = 0;
    for (int s = 0; s < seg && rc == 0; s++)
        if (write_all(ofd, jobs[s].out, jobs[s].out_n) < 0)
            rc = -1;
    if (rc == 0 && fsync(ofd) != 0)
        rc = -1;
    if (close(ofd) != 0 && rc == 0)
        rc = -1;
    for (int s = 0; s < seg; s++)
        free(jobs[s].out);
    free(data);
    if (rc < 0) {
        int e = errno;
        unlink(tmppath);
        errno = e;
        return PyErr_SetFromErrnoWithFilename(PyExc_OSError, tmppath);
    }
    if (rename(tmppath, outpath) != 0)
        return PyErr_SetFromErrnoWithFilename(PyExc_OSError, outpath);
    Py_RETURN_NONE;
}

/* ================================================================== */
static PyMethodDef module_methods[] = {
    {"clean", (PyCFunction)py_clean, METH_FASTCALL,
     "clean(bytes-like) -> bytes; single entry."},
    {"clean_batch", (PyCFunction)py_clean_batch,
     METH_VARARGS | METH_KEYWORDS,
     "clean_batch(iterable, workers=0) -> list[bytes]."},
    {"clean_file", (PyCFunction)py_clean_file,
     METH_VARARGS | METH_KEYWORDS,
     "clean_file(in_path, out_path, workers=0); atomic output."},
    {NULL},
};

static struct PyModuleDef moduledef = {
    PyModuleDef_HEAD_INIT, "textclean._ext", NULL, -1, module_methods,
};

PyMODINIT_FUNC PyInit__ext(void) {
    if (PyType_Ready(&ChunkerType) < 0 || PyType_Ready(&CleanerType) < 0)
        return NULL;
    PyObject *m = PyModule_Create(&moduledef);
    if (!m)
        return NULL;
    Py_INCREF(&ChunkerType);
    if (PyModule_AddObject(m, "Chunker", (PyObject *)&ChunkerType) < 0) {
        Py_DECREF(&ChunkerType);
        Py_DECREF(m);
        return NULL;
    }
    Py_INCREF(&CleanerType);
    if (PyModule_AddObject(m, "Cleaner", (PyObject *)&CleanerType) < 0) {
        Py_DECREF(&CleanerType);
        Py_DECREF(m);
        return NULL;
    }
    PyModule_AddStringConstant(m, "UNICODE_VERSION", "15.0.0");
    return m;
}
