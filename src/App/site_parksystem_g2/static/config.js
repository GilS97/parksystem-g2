// config.js - reglages du broker, partages entre la page principale et la page Parametres
// Les reglages sont gardes dans le navigateur (localStorage) : ils restent apres un rechargement.

const CLE_CONFIG = "parksystem_config";
const CLE_MOT_DE_PASSE = "parksystem_mdp";

// Valeurs utilisees tant que rien n'a ete enregistre
const CONFIG_DEFAUT = {
  hote: "broker.hivemq.com",
  port: 8000,
  chemin: "/mqtt",
  securise: false,     // false = ws://   true = wss:// (chiffre)
  groupe: "G2",
  userId: "u17",
  identifiant: "",     // compte MQTT, vide si le broker n'en demande pas
  motDePasse: ""
};

function chargerConfig() {
  // On part des valeurs par defaut, puis on remplace par ce qui a ete enregistre
  const config = Object.assign({}, CONFIG_DEFAUT);
  try {
    const texte = localStorage.getItem(CLE_CONFIG);
    if (texte) {
      Object.assign(config, JSON.parse(texte));
    }
    // Le mot de passe est range a part, dans sessionStorage :
    // il disparait a la fermeture de l'onglet au lieu de rester sur le disque.
    config.motDePasse = sessionStorage.getItem(CLE_MOT_DE_PASSE) || "";
  } catch (e) {
    // Stockage bloque ou contenu abime : on garde les valeurs par defaut
  }
  return config;
}

function enregistrerConfig(config) {
  // On copie tout sauf le mot de passe dans localStorage
  const copie = Object.assign({}, config);
  delete copie.motDePasse;
  localStorage.setItem(CLE_CONFIG, JSON.stringify(copie));
  sessionStorage.setItem(CLE_MOT_DE_PASSE, config.motDePasse || "");
}

function effacerConfig() {
  localStorage.removeItem(CLE_CONFIG);
  sessionStorage.removeItem(CLE_MOT_DE_PASSE);
}

// Fabrique l'adresse complete, par exemple ws://broker.hivemq.com:8000/mqtt
function urlBroker(config) {
  const protocole = config.securise ? "wss" : "ws";
  return protocole + "://" + config.hote + ":" + config.port + config.chemin;
}

// Options de connexion communes aux deux pages
function optionsMqtt(config, prefixe) {
  const options = {
    clientId: prefixe + "_" + config.groupe + "_" + Math.random().toString(16).slice(2),
    connectTimeout: 5000
  };
  if (config.identifiant !== "") {
    options.username = config.identifiant;
    options.password = config.motDePasse;
  }
  return options;
}
