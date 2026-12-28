#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include "affichage.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/select.h>
#include <unistd.h>

enum etat_lecture_fifo {
  LECTURE_ERREUR = -1,
  LECTURE_EOF = 0,
  LECTURE_OK = 1,
  LECTURE_EAGAIN = 2
};

static volatile sig_atomic_t maj_recue = 0;
static volatile sig_atomic_t arret_affichage = 0;

static void gestionnaire_sigusr1(int sig) {
  (void)sig;
  maj_recue = 1;
}

static void gestionnaire_arret(int sig) {
  (void)sig;
  arret_affichage = 1;
}

static int installer_signaux_affichage(void) {
  struct sigaction sa;
  sigemptyset(&sa.sa_mask);
  sa.sa_flags = 0;

  sa.sa_handler = gestionnaire_sigusr1;
  if (sigaction(SIGUSR1, &sa, NULL) == -1) {
    perror("sigaction SIGUSR1 affichage");
    return -1;
  }

  sa.sa_handler = gestionnaire_arret;
  if (sigaction(SIGTERM, &sa, NULL) == -1) {
    perror("sigaction SIGTERM affichage");
    return -1;
  }
  if (sigaction(SIGINT, &sa, NULL) == -1) {
    perror("sigaction SIGINT affichage");
    return -1;
  }

  sa.sa_handler = SIG_IGN;
  if (sigaction(SIGPIPE, &sa, NULL) == -1) {
    perror("sigaction SIGPIPE affichage");
    return -1;
  }

  return 0;
}

static char nom_zone(destination dest) {
  switch (dest) {
    case ZONE_A:
      return 'A';
    case ZONE_B:
      return 'B';
    case ZONE_C:
      return 'C';
    default:
      return '?';
  }
}

static int lire_etat_fifo_nb(int fd, etat_centre *etat,
                             const sigset_t *mask_unblocked) {
  char *ptr = (char *)etat;
  size_t total_lu = 0;
  size_t a_lire = sizeof(*etat);

  while (total_lu < a_lire) {
    ssize_t n = read(fd, ptr + total_lu, a_lire - total_lu);
    if (n > 0) {
      total_lu += (size_t)n;
      continue;
    }
    if (n == 0) {
      return LECTURE_EOF;
    }
    if (errno == EINTR) {
      continue;
    }
    if (errno == EAGAIN || errno == EWOULDBLOCK) {
      if (total_lu == 0) {
        return LECTURE_EAGAIN;
      }
      if (fd >= FD_SETSIZE) {
        return LECTURE_ERREUR;
      }
      fd_set rfds;
      FD_ZERO(&rfds);
      FD_SET(fd, &rfds);
      int ready = pselect(fd + 1, &rfds, NULL, NULL, NULL, mask_unblocked);
      if (ready == -1 && errno != EINTR) {
        perror("pselect FIFO_TRI_AFFICHAGE");
        return LECTURE_ERREUR;
      }
      continue;
    }
    perror("read FIFO_TRI_AFFICHAGE");
    return LECTURE_ERREUR;
  }

  return LECTURE_OK;
}

void afficher_etat_console(const etat_centre *etat) {
  printf("\n========== ETAT DU CENTRE DE TRI ==========\n");
  printf("Colis traites : %zu / %d | Poids total : %.2f kg\n",
         etat->nb_colis_total, OBJECTIF_COLIS, etat->poids_total);
  printf("  Zone A : %zu colis (%.2f kg)\n", etat->zones[ZONE_A].nb_colis,
         etat->zones[ZONE_A].poids_total);
  printf("  Zone B : %zu colis (%.2f kg)\n", etat->zones[ZONE_B].nb_colis,
         etat->zones[ZONE_B].poids_total);
  printf("  Zone C : %zu colis (%.2f kg)\n", etat->zones[ZONE_C].nb_colis,
         etat->zones[ZONE_C].poids_total);

  if (etat->a_un_colis) {
    printf("Dernier colis : ID=%s | Destination=%c | Poids=%.2f kg\n",
           etat->dernier_colis.id, nom_zone(etat->dernier_colis.dest),
           etat->dernier_colis.poids);
  } else {
    printf("Dernier colis : aucun\n");
  }

  if (etat->objectif_atteint) {
    printf(">>> OBJECTIF DE %d COLIS ATTEINT : ARRET AUTOMATIQUE <<<\n",
           OBJECTIF_COLIS);
  } else if (etat->fin_simulation) {
    printf(">>> FIN DE SIMULATION DEMANDEE <<<\n");
  }
  printf("===========================================\n");
  fflush(stdout);
}

static void journaliser_colis(FILE *journal, const etat_centre *etat) {
  if (journal == NULL || !etat->nouveau_colis) {
    return;
  }

  fprintf(journal, "COLIS id=%s dest=%c poids=%.2f total=%zu/%d\n",
          etat->dernier_colis.id, nom_zone(etat->dernier_colis.dest),
          etat->dernier_colis.poids, etat->nb_colis_total, OBJECTIF_COLIS);
  fflush(journal);
}

int lancer_processus_affichage(void) {
  if (installer_signaux_affichage() == -1) {
    return EXIT_FAILURE;
  }

  int fd_fifo = -1;
  while (fd_fifo == -1) {
    fd_fifo = open(FIFO_TRI_AFFICHAGE, O_RDONLY);
    if (fd_fifo == -1) {
      if (errno == EINTR && !arret_affichage) {
        continue;
      }
      perror("open FIFO_TRI_AFFICHAGE (affichage)");
      return EXIT_FAILURE;
    }
  }

  int flags = fcntl(fd_fifo, F_GETFL, 0);
  if (flags == -1 || fcntl(fd_fifo, F_SETFL, flags | O_NONBLOCK) == -1) {
    perror("fcntl O_NONBLOCK FIFO_TRI_AFFICHAGE");
    close(fd_fifo);
    return EXIT_FAILURE;
  }

  sigset_t mask_bloque;
  sigemptyset(&mask_bloque);
  sigaddset(&mask_bloque, SIGUSR1);
  sigaddset(&mask_bloque, SIGTERM);
  sigaddset(&mask_bloque, SIGINT);
  if (sigprocmask(SIG_BLOCK, &mask_bloque, NULL) == -1) {
    perror("sigprocmask SIG_BLOCK affichage");
    close(fd_fifo);
    return EXIT_FAILURE;
  }

  sigset_t mask_unblocked;
  if (sigprocmask(SIG_SETMASK, NULL, &mask_unblocked) == -1) {
    perror("sigprocmask get affichage");
    close(fd_fifo);
    return EXIT_FAILURE;
  }
  sigdelset(&mask_unblocked, SIGUSR1);
  sigdelset(&mask_unblocked, SIGTERM);
  sigdelset(&mask_unblocked, SIGINT);

  FILE *journal = fopen(FICHIER_JOURNAL, "a");
  if (journal == NULL) {
    perror("fopen journal");
    close(fd_fifo);
    return EXIT_FAILURE;
  }

  fprintf(journal, "--- Nouvelle session de tri ---\n");
  fflush(journal);

  bool eof_recu = false;
  while (!eof_recu) {
    if (!maj_recue && !arret_affichage) {
      sigsuspend(&mask_unblocked);
    }
    maj_recue = 0;

    for (;;) {
      etat_centre etat;
      int res = lire_etat_fifo_nb(fd_fifo, &etat, &mask_unblocked);
      if (res == LECTURE_OK) {
        journaliser_colis(journal, &etat);
        afficher_etat_console(&etat);
        if (etat.est_reponse_etat && etat.pid_tri > 0) {
          kill(etat.pid_tri, SIGUSR2);
        }
      } else if (res == LECTURE_EAGAIN) {
        break;
      } else {
        eof_recu = true;
        break;
      }
    }

    if (arret_affichage && !eof_recu) {
      break;
    }
  }

  fclose(journal);
  close(fd_fifo);
  return EXIT_SUCCESS;
}
