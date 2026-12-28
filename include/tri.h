#ifndef TRI_H
#define TRI_H

#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <sys/types.h>

#include "colis.h"

typedef struct contexte_tri {
  int fd_fifo_main;
  int fd_fifo_affichage;

  int pipe_routage[2];
  int pipes_zones[NB_ZONES][2];
  int pipe_supervision[2];

  etat_centre etat;
  _Atomic int objectif_atteint;

  pthread_t th_main;
  pthread_t th_routage;
  pthread_t th_zones[NB_ZONES];
  pthread_t th_supervision;

  pid_t pid_main;
  pid_t pid_affichage;
} contexte_tri;

typedef struct arg_zone {
  contexte_tri *ctx;
  destination zone;
} arg_zone;

int lancer_processus_tri(pid_t pid_main, pid_t pid_affichage);

void *thread_tri_routage(void *arg);
void *thread_zone(void *arg);
void *thread_supervision(void *arg);

char destination_vers_char(destination dest);
bool char_vers_destination(char c, destination *out_dest);
type_commande analyser_commande(const char *ligne, colis *out_colis);

#endif
