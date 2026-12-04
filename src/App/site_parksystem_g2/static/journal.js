// journal.js - ParkSystem : journal des droits, reserve a l'administrateur
// Utilise session.js (estAdmin, session)

const infoJournal   = document.getElementById("info-journal");
const corpsJournal  = document.getElementById("corps-journal");
const tableJournal  = document.getElementById("table-journal");
const boutonJournal = document.getElementById("charger-journal");

function messageJournal(texte, type) {
  infoJournal.textContent = texte;
  infoJournal.className = "message " + type;
}

async function chargerJournal() {
  corpsJournal.replaceChildren();
  messageJournal("Chargement…", "info");

  try {
    const reponse = await fetch("/api/journal", { headers: { "Authorization": "Bearer " + session.jeton } });
    if (reponse.status === 401 || reponse.status === 403) {
      // Le serveur refuse : la session a expire ou le compte n'est pas administrateur
      tableJournal.hidden = true;
      boutonJournal.hidden = true;
      messageJournal("Accès refusé. Reconnectez-vous avec un compte administrateur.", "erreur");
      return;
    }
    if (!reponse.ok) {
      throw new Error("erreur HTTP " + reponse.status);
    }

    const lignes = await reponse.json();
    for (const l of lignes) {
      // Une case vide signifie "pas d'information" : rien n'a ete recu de la barriere
      let passage = "";
      if (l.passage === true) passage = "oui";
      if (l.passage === false) passage = "non";

      const cases = [
        l.recue_le,
        l.utilisateur_id,
        l.action,
        l.autorisee ? "oui" : "non",
        l.motif,
        l.ack || "",
        l.etat_final || "",
        passage
      ];
      const tr = corpsJournal.insertRow();
      for (const valeur of cases) {
        tr.insertCell().textContent = valeur;    // textContent : pas de HTML injecte
      }
    }
    tableJournal.hidden = false;
    messageJournal(lignes.length + " demande(s)", "info");
  } catch (e) {
    messageJournal("Journal indisponible (" + e.message + ").", "erreur");
  }
}

// La page ne sert qu'a l'administrateur. Ce controle n'est qu'un confort d'affichage :
// la vraie verification est faite par le serveur a chaque appel de /api/journal.
if (estAdmin()) {
  boutonJournal.hidden = false;
  boutonJournal.addEventListener("click", chargerJournal);
  chargerJournal();
} else {
  messageJournal("Page réservée à l'administrateur. Connectez-vous avec un compte administrateur.", "erreur");
}
