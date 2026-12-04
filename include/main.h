#pragma once

#include <stdbool.h>
#include <stddef.h>

/* Lit une ligne sur un descripteur de fichier (interrompable par un signal). */
int lire_ligne_fd(int fd, char *buffer, size_t taille_max);

/* Installe les gestionnaires de signaux pour le processus main. */
int installer_signaux_main(void);

/* Boucle principale de lecture des commandes utilisateur (stdin -> FIFO). */
void boucle_commandes_main(int fd_fifo_tri);
