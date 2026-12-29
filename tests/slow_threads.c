/* Preloaded into the daemon: whoever waits for a thread to come up notices
 * late, as happens on a busy machine. POSIX allows a wait to end early, so
 * sleeping instead of waiting is correct, only slow. */
#include <pthread.h>
#include <unistd.h>

int pthread_cond_wait(pthread_cond_t *cond, pthread_mutex_t *mutex)
{
	pthread_mutex_unlock(mutex);
	usleep(700000);
	pthread_mutex_lock(mutex);
	return 0;
}
