#ifndef MAIN_H
#define MAIN_H

#include <stdbool.h>
#include <stddef.h>

typedef enum statut_lecture_ligne {
  LIGNE_OK = 0,
  LIGNE_EOF,
  LIGNE_TROP_LONGUE,
  LIGNE_INTERROMPUE,
  LIGNE_ERREUR
} statut_lecture_ligne;

statut_lecture_ligne lire_ligne_fd(int fd, char *buffer, size_t taille_max);

int installer_signaux_main(void);

void boucle_commandes_main(int fd_fifo_tri);

#endif
