// connexion.js - ParkSystem : page de connexion
// Utilise session.js (enregistrerSession, estConnecte, session)

const formConnexion    = document.getElementById("form-connexion");
const blocConnecte     = document.getElementById("bloc-connecte");
const messageConnexion = document.getElementById("message-connexion");

function messageUtilisateur(texte, type) {
  messageConnexion.textContent = texte;
  messageConnexion.className = "message " + type;
}

// Deja connecte : on montre qui est connecte a la place du formulaire
if (estConnecte()) {
  formConnexion.hidden = true;
  blocConnecte.hidden = false;
  document.getElementById("info-utilisateur").textContent =
    "Vous êtes connecté : " + session.nom + " (" + session.userId + ", " + session.role + ")";
}

formConnexion.addEventListener("submit", async (evenement) => {
  evenement.preventDefault();   // pas de rechargement de la page

  const userId = document.getElementById("champ-user").value.trim();
  const motDePasse = document.getElementById("champ-mdp").value;
  if (userId === "" || motDePasse === "") {
    messageUtilisateur("Saisir l'identifiant et le mot de passe.", "erreur");
    return;
  }

  messageUtilisateur("Connexion…", "info");
  try {
    const reponse = await fetch("/api/connexion", {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ user_id: userId, mot_de_passe: motDePasse })
    });

    if (reponse.status === 401) {
      messageUtilisateur("Identifiant ou mot de passe incorrect.", "erreur");
      return;
    }
    if (!reponse.ok) {
      throw new Error("erreur HTTP " + reponse.status);
    }

    const donnees = await reponse.json();
    enregistrerSession({ jeton: donnees.jeton, nom: donnees.nom, role: donnees.role, userId: userId });

    // Connexion reussie : on va a la page de la barriere
    location.href = "index.html";
  } catch (e) {
    messageUtilisateur("Service des droits injoignable (" + e.message + ").", "erreur");
  }
});
