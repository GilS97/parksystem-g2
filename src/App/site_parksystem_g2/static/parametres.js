// parametres.js - page de reglage du broker
// Utilise les fonctions de config.js (chargerConfig, enregistrerConfig, urlBroker...)

const formulaire = document.getElementById("formulaire");
const elMessage  = document.getElementById("message");
const champs = {
  hote:        document.getElementById("hote"),
  port:        document.getElementById("port"),
  chemin:      document.getElementById("chemin"),
  securise:    document.getElementById("securise"),
  identifiant: document.getElementById("identifiant"),
  motDePasse:  document.getElementById("motDePasse"),
  groupe:      document.getElementById("groupe"),
  userId:      document.getElementById("userId")
};

// Affiche un texte sous le formulaire. type = "ok", "erreur" ou "info".
function message(texte, type) {
  elMessage.textContent = texte;
  elMessage.className = "message " + type;
}

// Recopie une configuration dans les champs du formulaire
function remplir(config) {
  champs.hote.value = config.hote;
  champs.port.value = config.port;
  champs.chemin.value = config.chemin;
  champs.securise.checked = config.securise;
  champs.identifiant.value = config.identifiant;
  champs.motDePasse.value = config.motDePasse;
  champs.groupe.value = config.groupe;
  champs.userId.value = config.userId;
  majApercu();
}

// Lit le formulaire et renvoie une configuration (sans la verifier)
function lire() {
  let chemin = champs.chemin.value.trim();
  if (chemin !== "" && !chemin.startsWith("/")) {
    chemin = "/" + chemin;   // on ajoute le / oublie
  }
  return {
    hote: champs.hote.value.trim(),
    port: Number(champs.port.value),
    chemin: chemin,
    securise: champs.securise.checked,
    identifiant: champs.identifiant.value.trim(),
    motDePasse: champs.motDePasse.value,
    groupe: champs.groupe.value.trim().toUpperCase(),
    userId: champs.userId.value.trim()
  };
}

// Renvoie un texte d'erreur, ou "" si tout est correct
function verifier(config) {
  if (config.hote === "") {
    return "L'adresse du broker est obligatoire.";
  }
  if (config.hote.includes("/") || config.hote.includes(" ")) {
    return "L'adresse ne doit contenir ni ws:// ni espace : seulement le nom ou l'IP.";
  }
  if (!Number.isInteger(config.port) || config.port < 1 || config.port > 65535) {
    return "Le port doit être un nombre entre 1 et 65535.";
  }
  if (config.groupe === "") {
    return "Le groupe est obligatoire (exemple : G2).";
  }
  // Ces caracteres ont un sens special dans un topic MQTT
  if (/[\/#+\s]/.test(config.groupe)) {
    return "Le groupe ne doit contenir ni /, ni #, ni +, ni espace.";
  }
  if (config.userId === "") {
    return "L'identifiant utilisateur est obligatoire.";
  }
  if (config.motDePasse !== "" && config.identifiant === "") {
    return "Un mot de passe est saisi sans identifiant.";
  }
  return "";
}

// Montre en direct l'adresse et les topics qui seront utilises
function majApercu() {
  const config = lire();
  document.getElementById("apercu").textContent = urlBroker(config);
  document.getElementById("apercu-topics").textContent = "PARK/" + (config.groupe || "?") + "/…";
}

// ----- Enregistrer -----
formulaire.addEventListener("submit", (evenement) => {
  evenement.preventDefault();   // on empeche le rechargement de la page

  const config = lire();
  const erreur = verifier(config);
  if (erreur !== "") {
    message(erreur, "erreur");
    return;
  }

  enregistrerConfig(config);
  remplir(config);
  message("Paramètres enregistrés. Ils s'appliquent à la page Barrière.", "ok");
});

// ----- Tester la connexion (sans enregistrer) -----
document.getElementById("tester").addEventListener("click", () => {
  const config = lire();
  const erreur = verifier(config);
  if (erreur !== "") {
    message(erreur, "erreur");
    return;
  }

  message("Test en cours…", "info");

  const options = optionsMqtt(config, "test");
  options.reconnectPeriod = 0;   // un seul essai, pas de reconnexion automatique
  const essai = mqtt.connect(urlBroker(config), options);

  // Si rien ne se passe au bout de 6 secondes, on abandonne
  const minuterie = setTimeout(() => {
    essai.end(true);
    message("Pas de réponse du broker. Vérifier l'adresse, le port et le pare-feu.", "erreur");
  }, 6000);

  essai.on("connect", () => {
    clearTimeout(minuterie);
    essai.end();
    message("Connexion réussie à " + urlBroker(config), "ok");
  });

  essai.on("error", (e) => {
    clearTimeout(minuterie);
    essai.end(true);
    message("Connexion refusée : " + e.message, "erreur");
  });
});

// ----- Valeurs par defaut -----
document.getElementById("defaut").addEventListener("click", () => {
  effacerConfig();
  remplir(chargerConfig());
  message("Valeurs par défaut rétablies.", "info");
});

// Mise a jour de l'apercu a chaque frappe
formulaire.addEventListener("input", majApercu);

// Au chargement de la page, on affiche ce qui est enregistre
remplir(chargerConfig());
